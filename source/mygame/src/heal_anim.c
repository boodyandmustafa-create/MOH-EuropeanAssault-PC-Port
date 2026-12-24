/* HEAL ANIMATION (2026-12-02). Included by game_patches.c after smoke.c; no other file includes it.
 *
 * Using a medkit is not instant any more: the player gets a short first-person animation and his health rises only when it ends.
 * It is the player's OWN left hand: the gun is dropped out of the view (g_heal_wlow, gun_sway_view's weapon pass in recomp_manual.c) and the
 * game's own left-arm mesh is moved by the executor (heal_hand_edit in nv2a_pb_exec.c: the arm's bone matrices are rewritten, nothing is drawn
 * extra). This file only decides WHEN and HOW FAR: it reads the choreography (mods\recomp\heal\morphine_hand.txt, read again at every heal start, so it
 * can be tuned without a rebuild), turns the keys into a rotation + offset in the camera's axes and hands them to the executor.
 *  - Morphine (the first deliverable; every heal setting uses it for now): lift, turn the palm to the chest, thrust in, hold, return.
 *  - Bandage: not yet (needs the right-hand part, later).
 * Fire / aim / jump / weapon keys are held back through the pad filter (game_heal_pad_block, recomp_manual.c fc_filter) while it plays; walking and
 * looking stay.
 *
 * The game's own medkit code is sub_0011B4F0 (this = the player: the medkit count at +0x3BC, heals max * [0x376538], sound, HUD event).
 * A hook at its entry (marker HEAL in recomp_0032.c, a regen loses it) calls game_heal_intercept: when an animation is wanted it starts it and the call
 * returns at once; when the animation ends heal_poll calls the ORIGINAL with the bypass flag set, so the count, the heal, the sound and the HUD
 * all stay the game's own. A death or a pause-menu-less abort never calls it (no medkit is lost).
 *
 * Choreography file: one key per line, "t dx dy dz align tx ty tz" (seconds; metres right / up / forward relative to where the left hand is when
 * the heal starts; align 0..1 = how far the syringe is turned to point along (tx ty tz) in the camera's axes); '#' starts a comment; a line
 * "syr ox oy oz size" places the syringe in the palm. The first and the last key are at rest (the hand re-grips the gun as the gun comes back).
 * The motion between keys is a smooth spline. The animation lasts until the last key. The executor (heal_hand_edit) also draws the syringe.
 *
 * Ini heal_anim, env RECOMP_HEAL_ANIM: 0 Off, anything else On. Default On. The kind is chosen by the health when the medkit is used (red = morphine,
 * yellow / green = bandage), there is no setting for it.
 * RECOMP_HEAL_LOG=1 logs every start / end and the hand's place at each key ([HEAL] lines; the executor's own lines are [HEALHAND]).
 */
#define HL_MAXKEY 32
extern void nv2a_heal_hand_set(int active, const float d[3], float align, const float tgt[3], int syr_on, const float syr[4], float roll);
extern void nv2a_heal_hand_elbow(const float f[3]);
extern void nv2a_heal_bandage_set(float prog);
extern void nv2a_heal_rhand_set(int on, const float off[3], const float ang[3]);
extern int nv2a_heal_hand_probe(float org[3], float cur[3], float raw[3], uint32_t *edits);
extern volatile float g_heal_wlow;                                  /* recomp_manual.c: 0..1, how far the gun is lowered */

static int s_hl_mode = -1;
static int s_hl_log;
static int s_hl_ph;                                                 /* 0 idle, 1 playing */
static int s_hl_kind;                                               /* 0 morphine, 1 bandage */
static int s_hl_last_kind = 1;
static int s_hl_bypass;
static uint32_t s_hl_player;
static double s_hl_t, s_hl_last_ms, s_hl_poll_ms, s_hl_logt;
static float s_hl_hp0;
static unsigned s_hl_cnt0;
static int s_hl_nlog;
static int s_hl_nk, s_hl_keylog;
static float s_hl_key[HL_MAXKEY][8];                                /* t dx dy dz align tx ty tz */
static float s_hl_srot[3];                                              /* the syrette's own turn in the palm (degrees about the palm's bind x, y, z) */
extern void nv2a_heal_syr_rot(const float r[3]);
static float s_hl_syr[4] ={ -0.035f, 0.030f, -0.027f, -0.75f };   /* the syrette in the palm's bind pose: offset x y z (m), size factor (real size: 11 cm with the needle, the hand is 18 cm) */
static float s_hl_roll = 0.0f;                                      /* an extra roll about the needle (degrees at full align; the forearm direction already fixes the palm) */
static float s_hl_elbow[3] = { -0.95f, -0.2f, -0.2f };              /* where the forearm points (hand -> elbow, camera axes) at full align: in from the left edge */
static float s_hl_tremor = 0.004f;                                  /* the hand's shake (m) while the syringe is up */

/* the built-in choreography (used when mods\recomp\heal\morphine_hand.txt is missing): the gun and the hand drop out of the picture together, the hand comes
 * up quickly at the bottom middle with the syringe (a little over, then settles), draws back, stabs fast towards the chest, holds, pulls out,
 * drops and comes back with the gun. Short gaps = quick moves, long gaps = slow ones. */
static const float k_hl_default[][8] = {
    { 0.00f,  0.000f,  0.000f,  0.000f, 0.0f,  0.0f,  0.0f,  1.0f },
    { 0.30f,  0.000f, -0.620f, -0.100f, 0.0f,  0.0f, -0.7f, -0.7f },     /* dropped with the gun */
    { 0.60f, -0.040f, -0.300f, -0.130f, 0.5f,  0.0f, -0.95f, -0.25f },   /* coming up fast */
    { 0.95f, -0.064f, -0.025f, -0.130f, 0.85f, 0.0f, -0.95f, -0.25f },   /* a little over the mark */
    { 1.12f, -0.064f, -0.050f, -0.135f, 0.9f,  0.0f, -0.95f, -0.25f },   /* settles */
    { 1.35f, -0.064f, -0.035f, -0.120f, 0.95f, 0.0f, -0.95f, -0.25f },   /* draws back to strike */
    { 1.47f, -0.064f, -0.090f, -0.165f, 1.0f,  0.0f, -0.95f, -0.25f },   /* the stab (fast) */
    { 1.56f, -0.064f, -0.100f, -0.170f, 1.0f,  0.0f, -0.95f, -0.25f },   /* pushed home: bottom middle of the picture = the middle of the chest */
    { 2.00f, -0.064f, -0.100f, -0.170f, 1.0f,  0.0f, -0.95f, -0.25f },   /* hold */
    { 2.25f, -0.064f, -0.045f, -0.135f, 0.8f,  0.0f, -0.95f, -0.25f },   /* pulled out */
    { 2.50f,  0.000f, -0.620f, -0.100f, 0.0f,  0.0f, -0.7f, -0.7f },     /* down again */
    { 2.95f,  0.000f,  0.000f,  0.000f, 0.0f,  0.0f,  0.0f,  1.0f },     /* back with the gun */
};

/* the bandage's built-in choreography (used when mods\recomp\heal\bandage_hand.txt is missing): the left forearm is held across the middle of the picture (the same
 * fist as the syrette's hold, forearm pointing left) while the gauze is wound round it from t = wrap start to wrap end, then the arm drops. */
static const float k_bd_default[][8] = {
    { 0.00f,  0.000f,  0.000f,  0.000f, 0.0f,  0.0f,  0.0f,  1.0f },
    { 0.30f,  0.000f, -0.620f, -0.100f, 0.0f,  0.0f, -0.7f, -0.7f },     /* dropped with the gun */
    { 0.70f, -0.044f, -0.150f, -0.119f, 0.6f,  0.0f, -0.95f, -0.25f },   /* coming up */
    { 1.00f, -0.044f,  0.035f, -0.119f, 1.0f,  0.0f, -0.95f, -0.25f },   /* held across the picture */
    { 1.80f, -0.050f,  0.030f, -0.119f, 1.0f,  0.0f, -0.95f, -0.25f },
    { 2.60f, -0.040f,  0.038f, -0.121f, 1.0f,  0.0f, -0.95f, -0.25f },
    { 3.40f, -0.044f,  0.035f, -0.119f, 1.0f,  0.0f, -0.95f, -0.25f },
    { 3.70f, -0.044f,  0.000f, -0.119f, 0.8f,  0.0f, -0.95f, -0.25f },
    { 3.95f,  0.000f, -0.620f, -0.100f, 0.0f,  0.0f, -0.7f, -0.7f },     /* down again */
    { 4.35f,  0.000f,  0.000f,  0.000f, 0.0f,  0.0f,  0.0f,  1.0f },     /* back with the gun */
};
static float s_hl_wrap[2] = { 1.00f, 3.20f };                       /* the bandage: the gauze is wound between these two times (seconds) */
static float s_hl_rh[6] = { 0.030f, -0.020f, 0.000f, 0.0f, 0.0f, 0.0f };   /* the bandage's right hand: its centre's offset from the roll (camera axes, m) and its turn (yaw, pitch, roll in degrees) from the gun grip */
/* sounds (game_sfx.c): when each starts (seconds since the heal began; < 0 = never), what was played, the voice handles. File line "snd <bandage|stab|grunt> <t>". */
extern int  game_heal_snd_play(int which);
extern void game_heal_snd_stop(int handle);
static float s_hl_snd_t[3];
static int   s_hl_snd_done[3], s_hl_snd_h[3];
static int s_hl_rh_on = 1;                                        /* the right hand takes part (file line "rhand off" turns it off) */

static void hl_cfg(void)
{
    const char *e;
    if (s_hl_mode >= 0)
        return;
    s_hl_mode = 1;
    e = getenv("RECOMP_HEAL_ANIM");
    if (e && e[0])
        s_hl_mode = atoi(e) > 0;                                    /* 0 Off, anything else On (the old 1..4 choices are gone: the kind follows the health) */
    e = getenv("RECOMP_HEAL_LOG");
    s_hl_log = e && e[0] == '1';
}
int  game_heal_get(void)        { hl_cfg(); return s_hl_mode; }
void game_heal_set(int m)       { hl_cfg(); s_hl_mode = m > 0; }
int  game_heal_active(void)     { return s_hl_ph != 0; }

static void hl_log(const char *fmt, ...)
{
    va_list ap;
    if (s_hl_nlog >= 400)
        return;
    s_hl_nlog++;
    va_start(ap, fmt);
    fputs("[HEAL] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* Read the keys (the file, else the built-in ones). */
static void hl_load_keys(void)
{
    const char *d = getenv("RECOMP_MODS_DIR");
    char path[MAX_PATH], line[256];
    FILE *f;
    int n = 0, i, k;
    snprintf(path, sizeof path, "%s\\recomp\\heal\\%s", d && d[0] ? d : "mods", s_hl_kind ? "bandage_hand.txt" : "morphine_hand.txt");
    s_hl_roll = 0.0f;                                               /* every file sets its own (a missing line = the default) */
    s_hl_syr[0] = -0.035f; s_hl_syr[1] = 0.030f; s_hl_syr[2] = -0.027f; s_hl_syr[3] = -0.75f;
    s_hl_srot[0] = s_hl_srot[1] = s_hl_srot[2] = 0.0f;
    s_hl_elbow[0] = -0.95f; s_hl_elbow[1] = -0.2f; s_hl_elbow[2] = -0.2f;
    s_hl_tremor = s_hl_kind ? 0.002f : 0.004f;
    s_hl_wrap[0] = 1.00f; s_hl_wrap[1] = 3.20f;
    s_hl_rh[0] = 0.030f; s_hl_rh[1] = -0.020f; s_hl_rh[2] = 0.0f; s_hl_rh[3] = s_hl_rh[4] = s_hl_rh[5] = 0.0f;
    s_hl_rh_on = 1;
    /* the defaults: the gauze sound starts a little before the winding (its own fade-in covers the first 0.2 s), the stab sound's hit (0.15 s into
     * the file) lands on the stab key (1.63 s), the grunt on the same instant; the bandage has no stab and no grunt, the syrette no gauze */
    s_hl_snd_t[0] = s_hl_kind ? 0.75f : -1.0f;
    s_hl_snd_t[1] = s_hl_kind ? -1.0f : 1.48f;
    s_hl_snd_t[2] = s_hl_kind ? -1.0f : 1.58f;
    f = fopen(path, "r");
    if (f) {
        while (n < HL_MAXKEY && fgets(line, sizeof line, f)) {
            float v[8];
            char *p = line;
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p == '#' || *p == '\r' || *p == '\n' || !*p)
                continue;
            if (!strncmp(p, "roll", 4)) {                           /* roll degrees: the palm turned to the right */
                float r1;
                if (sscanf(p + 4, "%f", &r1) == 1)
                    s_hl_roll = r1;
                continue;
            }
            if (!strncmp(p, "elbow", 5)) {                          /* elbow x y z: where the forearm points at full align */
                float e3[3];
                if (sscanf(p + 5, "%f %f %f", &e3[0], &e3[1], &e3[2]) == 3)
                    for (k = 0; k < 3; k++)
                        s_hl_elbow[k] = e3[k];
                continue;
            }
            if (!strncmp(p, "rhand", 5)) {                          /* rhand off | rhand ox oy oz yaw pitch roll: the right hand that holds the roll */
                float r6[6];
                if (!strncmp(p + 5 + strspn(p + 5, " 	"), "off", 3))
                    s_hl_rh_on = 0;
                else if (sscanf(p + 5, "%f %f %f %f %f %f", &r6[0], &r6[1], &r6[2], &r6[3], &r6[4], &r6[5]) == 6)
                    for (k = 0; k < 6; k++)
                        s_hl_rh[k] = r6[k];
                continue;
            }
            if (!strncmp(p, "snd", 3)) {                            /* snd bandage|stab|grunt t: when that sound starts (seconds; -1 = off) */
                char nm[16];
                float st;
                if (sscanf(p + 3, "%15s %f", nm, &st) == 2) {
                    int w = !strcmp(nm, "bandage") ? 0 : !strcmp(nm, "stab") ? 1 : !strcmp(nm, "grunt") ? 2 : -1;
                    if (w >= 0)
                        s_hl_snd_t[w] = st;
                }
                continue;
            }
            if (!strncmp(p, "wrap", 4)) {                         /* wrap t0 t1: the bandage's gauze is wound between these times */
                float w2[2];
                if (sscanf(p + 4, "%f %f", &w2[0], &w2[1]) == 2 && w2[1] > w2[0]) {
                    s_hl_wrap[0] = w2[0];
                    s_hl_wrap[1] = w2[1];
                }
                continue;
            }
            if (!strncmp(p, "tremor", 6)) {                         /* tremor metres: the shake of the hand while the syringe is up */
                float t1;
                if (sscanf(p + 6, "%f", &t1) == 1)
                    s_hl_tremor = t1;
                continue;
            }
            if (!strncmp(p, "syr", 3)) {                            /* syr ox oy oz size: the syringe's place in the palm's bind pose */
                float s4[4], r3[3] = { 0.0f, 0.0f, 0.0f };
                int got = sscanf(p + 3, "%f %f %f %f %f %f %f", &s4[0], &s4[1], &s4[2], &s4[3], &r3[0], &r3[1], &r3[2]);
                if (got >= 4) {                                     /* optional 3 more numbers: the syringe's own turn (degrees about the palm's x, y, z) */
                    for (k = 0; k < 4; k++)
                        s_hl_syr[k] = s4[k];
                    for (k = 0; k < 3; k++)
                        s_hl_srot[k] = r3[k];
                }
                continue;
            }
            if (sscanf(p, "%f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) != 8)
                continue;
            if (n > 0 && v[0] <= s_hl_key[n - 1][0])
                continue;                                           /* times must rise */
            for (k = 0; k < 8; k++)
                s_hl_key[n][k] = v[k];
            n++;
        }
        fclose(f);
    }
    if (n < 2) {
        const float (*kd)[8] = s_hl_kind ? k_bd_default : k_hl_default;
        n = s_hl_kind ? (int)(sizeof k_bd_default / sizeof k_bd_default[0]) : (int)(sizeof k_hl_default / sizeof k_hl_default[0]);
        for (i = 0; i < n; i++)
            for (k = 0; k < 8; k++)
                s_hl_key[i][k] = kd[i][k];
        hl_log("keys: %s %s, the built-in choreography (%d keys)", path, f ? "has fewer than 2 valid keys" : "not found", n);
    } else
        hl_log("keys: %s, %d keys, %.2f s", path, n, (double)s_hl_key[n - 1][0]);
    s_hl_nk = n;
}

static float hl_dur(void) { return s_hl_nk >= 2 ? s_hl_key[s_hl_nk - 1][0] : 1.0f; }

/* The pose at time t: Hermite spline through the keys (tangents from the neighbours), 7 channels (dx dy dz align tx ty tz). */
static void hl_pose(float t, float out[7])
{
    int i = 0, k;
    float t0, t1, h, u, u2, u3, h00, h10, h01, h11;
    if (t <= s_hl_key[0][0]) {
        for (k = 0; k < 7; k++)
            out[k] = s_hl_key[0][1 + k];
        return;
    }
    if (t >= s_hl_key[s_hl_nk - 1][0]) {
        for (k = 0; k < 7; k++)
            out[k] = s_hl_key[s_hl_nk - 1][1 + k];
        return;
    }
    while (i + 2 < s_hl_nk && t >= s_hl_key[i + 1][0])
        i++;
    t0 = s_hl_key[i][0];
    t1 = s_hl_key[i + 1][0];
    h = t1 - t0;
    u = (t - t0) / h;
    u2 = u * u;
    u3 = u2 * u;
    h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    h10 = u3 - 2.0f * u2 + u;
    h01 = -2.0f * u3 + 3.0f * u2;
    h11 = u3 - u2;
    for (k = 0; k < 7; k++) {
        float p0 = s_hl_key[i][1 + k], p1 = s_hl_key[i + 1][1 + k], m0, m1;
        m0 = i > 0 ? (p1 - s_hl_key[i - 1][1 + k]) / (t1 - s_hl_key[i - 1][0]) : 0.0f;
        m1 = i + 2 < s_hl_nk ? (s_hl_key[i + 2][1 + k] - p0) / (s_hl_key[i + 2][0] - t0) : 0.0f;
        out[k] = h00 * p0 + h10 * h * m0 + h01 * p1 + h11 * h * m1;
    }
}

static void hl_snd_cut(void)                                        /* an aborted heal: its sounds stop with it */
{
    int w;
    for (w = 0; w < 3; w++) {
        game_heal_snd_stop(s_hl_snd_h[w]);
        s_hl_snd_h[w] = 0;
    }
}

static void hl_stop(void)
{
    s_hl_ph = 0;
    g_heal_wlow = 0.0f;
    nv2a_heal_hand_set(0, NULL, 0.0f, NULL, 0, NULL, 0.0f);
}

/* MEDKIT RANDOM: the game heals max * [0x376538] (a fixed fraction) at every medkit. Here each use heals a random fraction of that
 * (0.25x .. 1.5x of the game's own value, never above the full health) so the player never knows how much the next medkit gives = more tension.
 * Called from the marker MEDKIT RANDOM in sub_0011B4F0 (recomp_0032.c), so it covers the animated heal and the instant one alike.
 * Env RECOMP_MEDKIT_RANDOM=0 gives the game's fixed amount back. Log: [MEDKIT] lines (first 20 uses). */
float game_medkit_frac(float base)
{
    static int on = -1, nl;
    static uint32_t rs;
    float f, r;
    if (on < 0) {
        const char *e = getenv("RECOMP_MEDKIT_RANDOM");
        on = !(e && e[0] == '0');
        rs = (uint32_t)GetTickCount() * 2654435761u + 0x9E3779B9u;
    }
    if (!on || !(base > 0.0f))
        return base;
    rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5;                   /* xorshift32 */
    r = (float)(rs >> 8) * (1.0f / 16777216.0f);                    /* 0..1 */
    f = 0.20f + 0.30f * r;                                          /* his call: 20 % .. 50 % of the full health (the game's own is a fixed 50 %) */
    if (nl < 20) {
        nl++;
        fprintf(stderr, "[MEDKIT] game fraction %.3f -> random %.3f\n", (double)base, (double)f);
    }
    return f;
}

/* The medkit's original code, with the hook let through. */
static void hl_run_original(uint32_t pl)
{
    uint32_t sv_eax = eax, sv_ecx = ecx, sv_edx = edx;
    s_hl_bypass = 1;
    ecx = pl;
    PUSH32(esp, 0x0011B4EFu);
    RECOMP_ABI_CALL(0x0011B4F0u, sub_0011B4F0);
    s_hl_bypass = 0;
    eax = sv_eax; ecx = sv_ecx; edx = sv_edx;
}

/* MEDKIT PICKUP: the game's pickup handler (sub_001188A0, item type 2) adds one medkit to the stock (+0x3BC); the player then presses the button.
 * Here a picked-up medkit heals AT ONCE when the health is not full: the stock is raised by one and the game's own medkit code runs (heal with the
 * random fraction above, sound, HUD) which takes it off again, so the count ends as it was. Full health (or any other case) = the game's own stock
 * behaviour, so no medkit is wasted. Marker MEDKIT PICKUP at loc_00119378 in recomp_0032.c.
 * Env RECOMP_MEDKIT_PICKUP=0 gives the stock behaviour back. The first 12 pickups log the item and source structs ([MEDKIT] item/src dwords). */
int game_medkit_pickup(uint32_t self, uint32_t item, uint32_t src)
{
    static int on = -1, nl;
    uint32_t pl = MEM32(0x3E8D08);
    float hp = 0.0f, mx = 0.0f;
    unsigned cnt, i;
    if (on < 0) {
        const char *e = getenv("RECOMP_MEDKIT_PICKUP");
        on = !(e && e[0] == '0');
    }
    if (!on || s_hl_bypass)
        return 0;
    {                                                               /* every pickup that goes to the stock says why (first 30), to find the odd cases */
        static int nd;
        const char *why = NULL;
        if (self != pl || pl < 0x80000000u || pl >= 0x84000000u)
            why = "the picker is not the player object";
        else if (s_hl_ph)
            why = "a heal animation is playing";
        else if (game_split_mode())
            why = "split screen";
        else {
            hp = MEMF(pl + 0x3B0u);
            mx = player_health_cap(pl, hp);
            if (!(hp > 0.0f))
                why = "health is 0";
            else if (hp >= mx - 0.5f)
                why = "the game counts this as full health (highest health seen)";
        }
        if (why) {
            if (nd < 30 && !(self != pl)) {
                nd++;
                fprintf(stderr, "[MEDKIT] pickup goes to the stock: %s (health %.1f, full health %.1f, stock %u)\n", why, (double)MEMF(pl + 0x3B0u), (double)mx, (unsigned)MEM32(pl + 0x3BCu));
            }
            return 0;                                               /* the medkit goes to the stock as before */
        }
    }
    if (nl < 12) {
        nl++;
        fprintf(stderr, "[MEDKIT] pickup at health %.1f of %.1f; item %08X:", (double)hp, (double)mx, (unsigned)item);
        if (item >= 0x80000000u && item < 0x84000000u)
            for (i = 0; i < 12; i++)
                fprintf(stderr, " %08X", (unsigned)MEM32(item + i * 4u));
        fprintf(stderr, " | src %08X:", (unsigned)src);
        if (src >= 0x80000000u && src < 0x84000000u)
            for (i = 0; i < 16; i++)
                fprintf(stderr, " %08X", (unsigned)MEM32(src + i * 4u));
        fputc('\n', stderr);
    }
    cnt = MEM32(pl + 0x3BCu);
    MEM32(pl + 0x3BCu) = cnt + 1u;
    hl_run_original(pl);
    return 1;
}

/* The hook at the entry of the game's medkit code. 1 = the call is taken over (do not run the original). */
int game_heal_intercept(uint32_t self)
{
    uint32_t pl = MEM32(0x3E8D08);
    float hp, mx;
    extern int game_scope_up(void);                                 /* recomp_manual.c */
    hl_cfg();
    static int nd;                                                  /* the first calls say why the animation was not taken */
    if (s_hl_bypass || s_hl_mode <= 0)
        return 0;
    if (self != pl || pl < 0x80000000u || pl >= 0x84000000u) {
        if (s_hl_log && nd < 12) { nd++; hl_log("declined: self %08X is not the player object %08X", (unsigned)self, (unsigned)pl); }
        return 0;
    }
    if (s_hl_ph)
        return 1;                                                   /* one at a time: more presses while it plays are eaten */
    if (game_split_mode() || game_freecam_active() || game_killcam_active() || game_deadeye_active() || recomp_menu_up() || MEM8(0x378964) == 1) {
        if (s_hl_log && nd < 12) { nd++; hl_log("declined: split / freecam / kill cam / dead eye / menu"); }
        return 0;
    }
    if (game_scope_up()) {
        if (s_hl_log && nd < 12) { nd++; hl_log("declined: scope up (the instant medkit)"); }
        return 0;                                                   /* the scope picture has no arms to move */
    }
    hp = MEMF(pl + 0x3B0u);
    mx = player_health_cap(pl, hp);
    if (MEM32(pl + 0x3BCu) == 0 || !(hp > 0.0f) || hp >= mx - 0.5f) {
        if (s_hl_log && nd < 12) { nd++; hl_log("declined: medkits %u, health %.1f, full health (peak) %.1f", (unsigned)MEM32(pl + 0x3BCu), (double)hp, (double)mx); }
        return 0;                                                   /* no medkit / dead / full health: the game answers (message) as before */
    }
    /* The kind follows the health, as the HUD ring shows it: red (under a quarter of the full health, the same limit the scope sway uses) = morphine
     * into the chest; yellow or green but not full = a bandage wound round the left forearm. */
    s_hl_kind = hp < 0.25f * mx ? 0 : 1;
    s_hl_last_kind = s_hl_kind;
    hl_load_keys();
    radio_stop();                                                   /* radio_call.c: the medkit takes the hand from the radio */
    s_hl_ph = 1;
    s_hl_t = 0.0;
    s_hl_keylog = 0;
    s_hl_snd_done[0] = s_hl_snd_done[1] = s_hl_snd_done[2] = 0;
    s_hl_snd_h[0] = s_hl_snd_h[1] = s_hl_snd_h[2] = 0;
    s_hl_logt = -1.0;
    s_hl_last_ms = s_hl_poll_ms = kc_now_ms();
    s_hl_player = pl;
    s_hl_hp0 = hp;
    s_hl_cnt0 = MEM32(pl + 0x3BCu);
    hl_log("START %s: health %.1f of %.1f, medkits %u, %.2f s", s_hl_kind ? "bandage" : "morphine", (double)hp, (double)mx, s_hl_cnt0, (double)hl_dur());
    return 1;
}

/* The pad filter asks: hold the buttons back (the sticks stay). A watchdog: when no look update came for 1.5 s (a scripted scene, the mission
 * ended) the animation is dropped, so the pad is never left blocked and the gun never left lowered. No medkit is lost (the original was not called). */
int game_heal_pad_block(void)
{
    radio_watchdog();                                               /* radio_call.c */
    if (s_hl_ph && kc_now_ms() - s_hl_poll_ms > 1500.0) {
        hl_snd_cut(); hl_log("aborted: no look update for 1.5 s (no heal, no medkit used)");
        hl_stop();
    }
    return s_hl_ph != 0;
}

/* Once a look update of the player (game_pc_note). */
static void heal_poll(uint32_t pc)
{
    double now;
    uint32_t pl;
    float dur, pose[7], d[3], wl, ramp = 0.35f;
    extern int game_scope_up(void);

    if (pc < 0x80000000u)
        return;
    hl_cfg();
    now = kc_now_ms();
    s_hl_poll_ms = now;
    if (!s_hl_ph)
        return;
    pl = MEM32(0x3E8D08);
    if (pl != s_hl_player || !(MEMF(pl + 0x3B0u) > 0.0f)) {
        hl_snd_cut(); hl_log("aborted: player gone or dead (no heal, no medkit used)");
        hl_stop();
        return;
    }
    if (s_hl_mode <= 0 || game_split_mode() || game_freecam_active() || game_killcam_active() || game_deadeye_active() || game_scope_up()) {
        hl_snd_cut(); hl_log("aborted: mode off, camera mode or scope (no heal, no medkit used)");
        hl_stop();
        return;
    }
    if (recomp_menu_up() || MEM8(0x378964) == 1) {                 /* paused: the animation waits */
        s_hl_last_ms = now;
        return;
    }
    {
        double dt = (now - s_hl_last_ms) * 0.001;
        s_hl_last_ms = now;
        if (dt < 0.0 || dt > 0.1)
            dt = 0.1;
        s_hl_t += dt;
    }
    dur = hl_dur();
    if (s_hl_t >= (double)dur) {
        float hp1;
        hl_stop();
        hl_run_original(pl);
        hp1 = MEMF(pl + 0x3B0u);
        hl_log("END: original medkit code run, health %.1f -> %.1f, medkits %u -> %u", (double)s_hl_hp0, (double)hp1, s_hl_cnt0, (unsigned)MEM32(pl + 0x3BCu));
        return;
    }
    {   /* the sounds of this heal, each once when its time comes */
        static const char *const snm[3] = { "bandage", "stab", "grunt" };
        int w;
        for (w = 0; w < 3; w++)
            if (!s_hl_snd_done[w] && s_hl_snd_t[w] >= 0.0f && s_hl_t >= (double)s_hl_snd_t[w]) {
                s_hl_snd_done[w] = 1;
                s_hl_snd_h[w] = game_heal_snd_play(w);
                hl_log("sound %s at %.2f s: %s", snm[w], s_hl_t, s_hl_snd_h[w] ? "playing" : "no file / refused");
            }
    }
    hl_pose((float)s_hl_t, pose);
    d[0] = pose[0]; d[1] = pose[1]; d[2] = pose[2];
    {   /* a soldier's hand is never still: a fine shake, stronger while the syringe is up (the amplitude follows align), two slow drifts besides */
        float tt = (float)s_hl_t, am = s_hl_tremor * (pose[3] < 0.0f ? 0.0f : pose[3] > 1.0f ? 1.0f : pose[3]);
        d[0] += am * (0.7f * sinf(tt * 53.0f) + 0.3f * sinf(tt * 31.0f + 1.3f)) + 0.006f * pose[3] * sinf(tt * 4.1f);
        d[1] += am * (0.7f * sinf(tt * 47.0f + 0.6f) + 0.3f * sinf(tt * 29.0f)) + 0.005f * pose[3] * sinf(tt * 3.3f + 0.8f);
        d[2] += am * 0.4f * sinf(tt * 41.0f + 2.1f);
    }
    nv2a_heal_hand_elbow(s_hl_elbow);
    nv2a_heal_syr_rot(s_hl_srot);
    nv2a_heal_hand_set(1, d, pose[3], pose + 4, s_hl_kind ? 0 : 1, s_hl_syr, s_hl_roll);
    if (s_hl_kind) {                                                /* the bandage: how much of the gauze is wound (eased in and out) */
        float pr = ((float)s_hl_t - s_hl_wrap[0]) / (s_hl_wrap[1] - s_hl_wrap[0]);
        pr = pr < 0.0f ? 0.0f : pr > 1.0f ? 1.0f : pr;
        nv2a_heal_bandage_set(pr * pr * (3.0f - 2.0f * pr) * 0.5f + pr * 0.5f);
        nv2a_heal_rhand_set(s_hl_rh_on, s_hl_rh, s_hl_rh + 3);
    }
    wl = (float)s_hl_t / ramp;                                      /* the gun goes down at the start and comes back at the end */
    if ((dur - (float)s_hl_t) / ramp < wl)
        wl = (dur - (float)s_hl_t) / ramp;
    g_heal_wlow = wl < 0.0f ? 0.0f : wl > 1.0f ? 1.0f : wl;
    if (s_hl_log) {                                                 /* where the hand is, at every key and every half second */
        int kk, hit = 0;
        for (kk = s_hl_keylog; kk < s_hl_nk; kk++)
            if (s_hl_t >= (double)s_hl_key[kk][0]) {
                s_hl_keylog = kk + 1;
                hit = 1;
            }
        if (hit || s_hl_t - s_hl_logt >= 0.5) {
            float org[3], cur[3], raw[3];
            uint32_t ed;
            int ok = nv2a_heal_hand_probe(org, cur, raw, &ed);
            s_hl_logt = s_hl_t;
            hl_log("t %.2f key %d pose d %.3f %.3f %.3f align %.2f needle %.2f %.2f %.2f wlow %.2f | hand %s: game's own (lowering undone) %.3f %.3f %.3f, raw %.3f %.3f %.3f -> now %.3f %.3f %.3f (m right/up/fwd), %u edited draws",
                   s_hl_t, s_hl_keylog, (double)pose[0], (double)pose[1], (double)pose[2], (double)pose[3], (double)pose[4], (double)pose[5], (double)pose[6], (double)g_heal_wlow,
                   ok ? "ok" : "NOT FOUND", (double)org[0], (double)org[1], (double)org[2], (double)raw[0], (double)raw[1], (double)raw[2], (double)cur[0], (double)cur[1],
                   (double)cur[2], (unsigned)ed);
        }
    }
}
