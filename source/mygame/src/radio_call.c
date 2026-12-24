/* RADIO CALL GESTURE (compiled as part of game_patches.c, between holt_voice.c and airstrike.c): while Holt calls in an air strike, his left
 * hand brings the SC-536 to his left ear, the thumb presses the button, and the hand goes back to the gun when the talk is over. Also the
 * radio's squelch.
 *
 * The hand is the heal hand's template mechanism (nv2a_pb_exec.c) with the user's own pose: mods\recomp\radio\radio_hand.txt, written by
 * tools\radio\serve.py on every change of the preview and read here at every call (no rebuild). The timing and the path are the preview's.
 * airstrike.c owns the voices: radio_begin() at the call, radio_talk(seconds) when Holt's line starts, radio_hq(seconds) when HQ answers.
 * No gesture (the voices go on) while healing, scoped, aiming, mounted, split screen, free camera, kill cam, Dead Eye or a menu; aiming or
 * changing the weapon during it brings the hand back the way it came. RECOMP_RADIO_ANIM=0 turns it off. */
extern void nv2a_heal_hand_set(int active, const float d[3], float align, const float tgt[3], int syr_on, const float syr[4], float roll);
extern void nv2a_heal_radio_set(float press, const float R[9], int antenna);
extern void nv2a_heal_radio_preload(void);
extern volatile float g_heal_wlow;
extern volatile int g_mkb_aim_held;
int game_heal_active(void);                             /* heal_anim.c */
int game_mount_active(void);                            /* high_recoil.c */

#define RC_DROP    0.30f        /* the gun's grip goes down */
#define RC_UP      0.85f        /* the radio is at the ear */
#define RC_PRESS   0.95f        /* the thumb on the button */
#define RC_DOWN_S  0.40f        /* the radio goes down */
#define RC_BACK_S  0.45f        /* the hand comes back to the gun */

static int      s_rc_on, s_rc_stay, s_rc_antenna, s_rc_abort, s_rc_aim;
static float    s_rc_t, s_rc_rel, s_rc_down, s_rc_ear[3], s_rc_ang[3];
static double   s_rc_ms;
static uint32_t s_rc_player, s_rc_weapon;

int game_radio_active(void) { return s_rc_on; }

/* the press / release of the radio's button: band-passed noise with a few crackles, on the HQ's voice (nothing of HQ plays at those moments) */
static void radio_squelch(float seconds)
{
    static int16_t buf[2][SFX_RATE / 2 * 2];
    int k = seconds > 0.25f, i, n = (int)(seconds * SFX_RATE);
    /* band pass, 1500 Hz, Q 0.8 */
    float w0 = 6.2831853f * 1500.0f / (float)SFX_RATE, al = sinf(w0) / 1.6f, a0 = 1.0f + al, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    if (!game_holt_get())
        return;
    if (n > SFX_RATE / 2) n = SFX_RATE / 2;
    for (i = 0; i < n; i++) {
        float e = (float)i / 300.0f, f = (float)(n - i) / 1500.0f, x, y;
        e = e > 1.0f ? 1.0f : e;
        e = f < e ? f : e;
        x = ((float)rand() / (float)RAND_MAX * 2.0f - 1.0f) * e * ((rand() % 500) == 0 ? 3.0f : 1.0f);
        y = (al * x - al * x2 + 2.0f * cosf(w0) * y1 - (1.0f - al) * y2) / a0;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        y *= 0.26f * 32767.0f;
        buf[k][i * 2] = buf[k][i * 2 + 1] = (int16_t)(y > 32767.0f ? 32767.0f : y < -32768.0f ? -32768.0f : y);
    }
    xa2_sfx_radio_play(1, buf[k], n, (float)game_holtvol_get() / 100.0f);
}

/* the user's pose file: the ear point, the hand's angles there, whether it stays for HQ's answer, the antenna */
static int radio_read(void)
{
    const char *d = getenv("RECOMP_MODS_DIR");
    char path[512], line[512];
    FILE *f;
    int got = 0;
    snprintf(path, sizeof path, "%s\\recomp\\radio\\radio_hand.txt", d && d[0] ? d : "mods");
    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[RADIO] no hand: %s not found (voice only)\n", path);
        return 0;
    }
    s_rc_stay = s_rc_antenna = 1;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "PIVOT", 5) && sscanf(line + 5, "%f %f %f", &s_rc_ear[0], &s_rc_ear[1], &s_rc_ear[2]) == 3)
            got |= 1;
        else if (!strncmp(line, "ANGLES", 6) && sscanf(line + 6, "%f %f %f", &s_rc_ang[0], &s_rc_ang[1], &s_rc_ang[2]) == 3)
            got |= 2;
        else if (!strncmp(line, "STAY", 4))
            s_rc_stay = atoi(line + 4) != 0;
        else if (!strncmp(line, "ANTENNA", 7))
            s_rc_antenna = atoi(line + 7) != 0;
    }
    fclose(f);
    if (got != 3)
        fprintf(stderr, "[RADIO] %s is incomplete (voice only)\n", path);
    return got == 3;
}

static uint32_t radio_weapon(uint32_t pc)
{
    uint32_t sol = MEM32(pc + 0x1CC), w;
    if (sol < 0x80000000u || sol >= 0x84000000u)
        return 0;
    w = MEM32(sol + 0x1128);
    return w >= 0x80000000u && w < 0x84000000u ? w : 0;
}

static int radio_mounted(uint32_t w)                    /* the weapon mount, or a mounted MG42 */
{
    char nm[32];
    int i;
    if (game_mount_active())
        return 1;
    for (i = 0; i < s_mmg_nobj; i++)
        if (s_mmg_objs[i] == w)
            return 1;
    return game_held_weapon_smg(nm, sizeof nm) && !_stricmp(nm, "MG42");
}

/* why the hand stays on the gun now (NULL = nothing against the gesture) */
static const char *radio_blocked(void)
{
    if (game_heal_active()) return "healing";
    if (game_split_mode() || game_freecam_active() || game_killcam_active() || game_deadeye_active()) return "split screen / free camera / kill cam / Dead Eye";
    if (recomp_menu_up() || MEM8(0x378964) == 1) return "a menu";
    if (game_scope_up()) return "scoped";               /* holding Aim is fine: that is how the spot is marked */
    return NULL;
}

static void radio_stop(void)
{
    static const float zero[4] = { 0, 0, 0, 0 };
    if (!s_rc_on)
        return;
    s_rc_on = 0;
    g_heal_wlow = 0.0f;
    nv2a_heal_hand_set(0, zero, 0.0f, zero, 0, zero, 0.0f);
}

/* from the pad read (heal_anim.c game_heal_pad_block): the player update stopped (death, cutscene, quit): let the hand and the gun go */
static void radio_watchdog(void)
{
    if (s_rc_on && kc_now_ms() - s_rc_ms > 1500.0) {
        fprintf(stderr, "[RADIO] gesture dropped: no player update\n");
        radio_stop();
    }
}

static int radio_begin(uint32_t pc)
{
    static int off = -1;
    const char *why;
    uint32_t w;
    if (off < 0) {
        const char *e = getenv("RECOMP_RADIO_ANIM");
        off = e && e[0] == '0';
    }
    radio_stop();
    if (off || pc < 0x80000000u)
        return 0;
    why = radio_blocked();
    w = radio_weapon(pc);
    if (!why && radio_mounted(w))
        why = "a mounted gun";
    if (why) {
        fprintf(stderr, "[RADIO] no gesture: %s\n", why);
        return 0;
    }
    if (!radio_read())
        return 0;
    nv2a_heal_radio_preload();                          /* the model is read here, never inside a draw */
    s_rc_on = 1;
    s_rc_aim = g_mkb_aim_held != 0;
    s_rc_abort = 0;
    s_rc_t = 0.0f;
    s_rc_rel = s_rc_down = 1e9f;
    s_rc_player = pc;
    s_rc_weapon = w;
    s_rc_ms = kc_now_ms();
    fprintf(stderr, "[RADIO] gesture: ear %.3f %.3f %.3f, angles %.0f %.0f %.0f, stay %d\n", (double)s_rc_ear[0], (double)s_rc_ear[1], (double)s_rc_ear[2],
            (double)s_rc_ang[0], (double)s_rc_ang[1], (double)s_rc_ang[2], s_rc_stay);
    return 1;
}

/* Holt's line starts now and lasts len seconds */
static void radio_talk(float len)
{
    if (!s_rc_on || s_rc_abort)
        return;
    s_rc_rel = s_rc_t + len;
    s_rc_down = s_rc_rel + (s_rc_stay ? 2.0f : 0.12f);      /* staying: HQ's answer moves this on */
}

/* HQ answers now, len seconds */
static void radio_hq(float len)
{
    if (s_rc_on && !s_rc_abort && s_rc_stay && s_rc_t < s_rc_down)
        s_rc_down = s_rc_t + len + 0.15f;
}

static float rc_smooth(float x)
{
    x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
    return x * x * (3.0f - 2.0f * x);
}

/* camera axes (x right, y up, z forward), degrees; the preview's rot(): Y (X Z) */
static void rc_rot(float yaw, float pitch, float roll, float R[9])
{
    float cy = cosf(yaw * 0.0174532925f), sy = sinf(yaw * 0.0174532925f), cp = cosf(pitch * 0.0174532925f), sp = sinf(pitch * 0.0174532925f);
    float cr = cosf(roll * 0.0174532925f), sr = sinf(roll * 0.0174532925f);
    float XZ[9] = { cr, -sr, 0.0f, cp * sr, cp * cr, -sp, sp * sr, sp * cr, cp };
    int k;
    for (k = 0; k < 3; k++) {
        R[k] = cy * XZ[k] + sy * XZ[6 + k];
        R[3 + k] = XZ[3 + k];
        R[6 + k] = -sy * XZ[k] + cy * XZ[6 + k];
    }
}

static void radio_poll(uint32_t pc)
{
    static const float zero[4] = { 0, 0, 0, 0 };
    static const float aref[3] = { 0.064f, -0.115f, 0.619f };   /* the executor's reference point of a raised hand */
    float d[3] = { 0, 0, 0 }, low[3], R[9], Rk[9], R0[9], press = 0.0f, al = 0.0f, ang = 1.0f, dt, t, dip;
    double now;
    int i, k;
    if (!s_rc_on)
        return;
    now = kc_now_ms();
    dt = (float)((now - s_rc_ms) / 1000.0);
    s_rc_ms = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    if (pc != s_rc_player || game_heal_active() || game_split_mode() || game_freecam_active() || game_killcam_active() || game_deadeye_active()) {
        radio_stop();
        return;
    }
    if (recomp_menu_up() || MEM8(0x378964) == 1)            /* paused: the hand waits */
        return;
    k = g_mkb_aim_held != 0 && !s_rc_aim;                   /* a NEW press of Aim (held since the call is fine) */
    if (!g_mkb_aim_held)
        s_rc_aim = 0;
    if (!s_rc_abort && (k || game_scope_up() || radio_weapon(pc) != s_rc_weapon)) {
        s_rc_abort = 1;                                     /* he needs his hands: back the way it came */
        if (s_rc_t > RC_UP)
            s_rc_t = RC_UP;
        fprintf(stderr, "[RADIO] gesture cut short (aim or weapon change); the voices go on\n");
    }
    s_rc_t += s_rc_abort ? -1.8f * dt : dt;
    t = s_rc_t;
    if (t > 60.0f || (s_rc_abort && t <= 0.0f) || (!s_rc_abort && (t >= s_rc_down + RC_DOWN_S + RC_BACK_S || (s_rc_rel > 1e8f && t > 6.0f)))) {
        radio_stop();
        return;
    }
    low[0] = s_rc_ear[0] - 0.02f; low[1] = s_rc_ear[1] - 0.52f; low[2] = s_rc_ear[2] + 0.02f;
    if (t < RC_DROP) {                                      /* the game's own grip drops out of the picture */
        float q = rc_smooth(t / RC_DROP);
        d[1] = -0.62f * q; d[2] = -0.10f * q;
    } else if (t < RC_UP) {                                 /* the radio comes up to the ear */
        float q = rc_smooth((t - RC_DROP) / (RC_UP - RC_DROP));
        al = 1.0f; ang = q;
        for (i = 0; i < 3; i++)
            d[i] = low[i] + (s_rc_ear[i] - low[i]) * q - aref[i];
        d[1] += 0.02f * sinf(q * 3.1415927f);
    } else if (t < s_rc_down) {
        al = 1.0f;
        for (i = 0; i < 3; i++)
            d[i] = s_rc_ear[i] - aref[i];
        d[0] += 0.0016f * sinf(t * 2.3f);
        d[1] += 0.0022f * sinf(t * 1.7f + 1.0f);
    } else if (t < s_rc_down + RC_DOWN_S) {
        float q = rc_smooth((t - s_rc_down) / RC_DOWN_S);
        al = 1.0f; ang = 1.0f - q;
        for (i = 0; i < 3; i++)
            d[i] = s_rc_ear[i] + (low[i] - s_rc_ear[i]) * q - aref[i];
    } else {                                                /* the hand comes back to the gun */
        float q = rc_smooth((t - s_rc_down - RC_DOWN_S) / RC_BACK_S);
        d[1] = -0.62f * (1.0f - q); d[2] = -0.10f * (1.0f - q);
    }
    if (t >= RC_PRESS)
        press = t < s_rc_rel ? rc_smooth((t - RC_PRESS) / 0.15f) : 1.0f - rc_smooth((t - s_rc_rel) / 0.12f);
    /* the pose file is recorded with the hand turned by its angles: k of the way = rot(k angles) rot(angles)^T */
    rc_rot(s_rc_ang[0] * ang, s_rc_ang[1] * ang, s_rc_ang[2] * ang, Rk);
    rc_rot(s_rc_ang[0], s_rc_ang[1], s_rc_ang[2], R0);
    for (i = 0; i < 3; i++)
        for (k = 0; k < 3; k++)
            R[i * 3 + k] = Rk[i * 3] * R0[k * 3] + Rk[i * 3 + 1] * R0[k * 3 + 1] + Rk[i * 3 + 2] * R0[k * 3 + 2];
    /* the gun sinks a few cm while the other hand is away (the preview's 7 cm) */
    dip = t / 0.35f;
    if (!s_rc_abort && (s_rc_down + RC_DOWN_S + RC_BACK_S - t) / 0.35f < dip)
        dip = (s_rc_down + RC_DOWN_S + RC_BACK_S - t) / 0.35f;
    dip = dip < 0.0f ? 0.0f : dip > 1.0f ? 1.0f : dip;
    g_heal_wlow = s_rc_aim ? 0.0f : 0.2f * dip;             /* aiming: the sights stay where they are */
    nv2a_heal_radio_set(press, R, s_rc_antenna);
    nv2a_heal_hand_set(1, d, al, zero, 0, zero, 0.0f);
}
