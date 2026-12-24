/*
 * game_sfx.c -- sounds of our own, played beside the game's audio (compiled as part of game_patches.c, after ai_tuning.c).
 *
 *   Pain / scream sounds   A soldier (enemy or friend) is hit by a bullet -> a pain sound; the hit that kills him -> a scream.
 *                          The player's health float (player + 0x3B0) drops -> a pain sound. The files are the user's own:
 *                            mods\recomp\sounds\pain\soldier\*.wav   soldier hit, still alive   (also mods\<pack>\sounds\pain\soldier)
 *                            mods\recomp\sounds\pain\death\*.wav     soldier killed (falls back to the soldier folder when empty)
 *                            mods\recomp\sounds\pain\player\*.wav    the player is hurt
 *                          Any PCM or float WAV (8/16/24/32 bit, mono or stereo, any rate) is read once at the first hit and
 *                          converted to 48 kHz stereo. With no files nothing plays. A random clip is chosen, never the same one
 *                          twice in a row. The sound goes to the effect voices of the XAudio2 backend (xa2_sfx_play), which
 *                          XAudio2 mixes on its own thread: no cost for the game thread beyond one call per hit.
 *                          A soldier's sound is quieter the farther he is (position at object + 0x90, like the player's).
 *   Scope sway             While a scope is up and the player's health is under the game's own low-health mark (a quarter of the
 *                          maximum: the constant at 0x2FF224 that sub_00118640 compares health / max against), the aim moves in a
 *                          slow wave. game_sway_take returns the CHANGE of that wave since the last call, added to the look
 *                          update's input (aim_inject_yaw / aim_inject_pitch), so the wave comes from the clock, not from the
 *                          frame rate, never drifts and fades in and out over a third of a second.
 *
 *   RECOMP_PAIN_SOUNDS=0/1 (ini pain_sounds)  RECOMP_PAIN_VOLUME=10..100 (ini pain_volume)
 *   RECOMP_SCOPE_SWAY=0/1 (ini scope_sway)    RECOMP_SCOPE_SWAY_STRENGTH=1..5 (ini scope_sway_strength)
 */
extern int  xa2_sfx_play(const int16_t *stereo48k, int frames, float vol, float pan, int loop);
extern void xa2_sfx_stop(int handle);
extern int  xa2_sfx_breath_busy(void);
extern int  xa2_sfx_breath_play(const int16_t *stereo48k, int frames, float vol);
extern void xa2_sfx_breath_volume(float vol);
extern void xa2_sfx_breath_stop(void);
void game_breath_stop(void);
extern int  game_scope_up(void);                 /* recomp_manual.c */
extern float game_zoom_scale(void);

#define SFX_MAXCLIPS 24
#define SFX_RATE     48000

typedef struct { int16_t *pcm; int frames; } SfxClip;
typedef struct { SfxClip c[SFX_MAXCLIPS]; int n, last; } SfxPool;
enum { SP_PLAYER, SP_SOLDIER, SP_DEATH, SP_BREATH, SP_HOLD, SP_GASP, SP_WHIZ, SP_HBAND, SP_HSTAB, SP_HGRUNT, SP_COUNT };
static SfxPool s_sp[SP_COUNT];
static int     s_sfx_loaded;

static unsigned sfx_u16(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8); }
static unsigned sfx_u32(const unsigned char *p) { return sfx_u16(p) | (sfx_u16(p + 2) << 16); }

/* one sample of frame idx, channel c, as a float in -1..1 */
static float sfx_smp(const unsigned char *d, int idx, int ch, int c, int bits, int is_float)
{
    const unsigned char *p = d + ((size_t)idx * (size_t)ch + (size_t)c) * (size_t)(bits / 8);
    if (is_float) {
        float v;
        memcpy(&v, p, 4);
        return v;
    }
    switch (bits) {
    case 8:  return ((float)p[0] - 128.0f) / 128.0f;
    case 16: return (float)(int16_t)sfx_u16(p) / 32768.0f;
    case 24: return (float)((int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) >> 8) / 8388608.0f;
    default: return (float)((double)(int32_t)sfx_u32(p) / 2147483648.0);
    }
}

static int sfx_load_wav(const char *path, SfxClip *out)
{
    FILE *f = fopen(path, "rb");
    unsigned char *b;
    long sz, pos;
    unsigned tag = 0, ch = 0, rate = 0, bits = 0;
    const unsigned char *data = NULL;
    size_t dlen = 0;
    int is_float, n_in, n_out, i, ok = 0;
    int16_t *pcm;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 44 || sz > 40L * 1024 * 1024 || !(b = (unsigned char *)malloc((size_t)sz))) {
        fclose(f);
        return 0;
    }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(b);
        return 0;
    }
    fclose(f);
    if (memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) {
        free(b);
        return 0;
    }
    for (pos = 12; pos + 8 <= sz;) {
        size_t len = sfx_u32(b + pos + 4), body = (size_t)pos + 8;
        if (len > (size_t)sz - body)
            len = (size_t)sz - body;                    /* a data chunk with a wrong size: take what is there */
        if (!memcmp(b + pos, "fmt ", 4) && len >= 16) {
            tag = sfx_u16(b + body);
            ch = sfx_u16(b + body + 2);
            rate = sfx_u32(b + body + 4);
            bits = sfx_u16(b + body + 14);
            if (tag == 0xFFFEu && len >= 26)
                tag = sfx_u16(b + body + 24);           /* extensible: the sub-format's first word */
        } else if (!memcmp(b + pos, "data", 4)) {
            data = b + body;
            dlen = len;
            break;
        }
        pos = (long)(body + len + (len & 1u));
    }
    is_float = tag == 3u && bits == 32u;
    if (!data || !((tag == 1u && (bits == 8u || bits == 16u || bits == 24u || bits == 32u)) || is_float) || ch < 1u || ch > 2u ||
        rate < 4000u || rate > 192000u) {
        free(b);
        return 0;
    }
    n_in = (int)(dlen / (ch * bits / 8u));
    if (n_in < 2) {
        free(b);
        return 0;
    }
    n_out = (int)((double)n_in * SFX_RATE / rate);
    if (n_out > SFX_RATE * 20)
        n_out = SFX_RATE * 20;                          /* a hit sound is never longer */
    pcm = (int16_t *)malloc((size_t)n_out * 4u);
    if (pcm) {
        for (i = 0; i < n_out; i++) {
            double src = (double)i * rate / SFX_RATE;
            int i0 = (int)src, i1;
            float fr, l0, l1, r0, r1, l, r;
            if (i0 > n_in - 1)
                i0 = n_in - 1;
            i1 = i0 + 1 < n_in ? i0 + 1 : i0;
            fr = (float)(src - i0);
            l0 = sfx_smp(data, i0, (int)ch, 0, (int)bits, is_float);
            l1 = sfx_smp(data, i1, (int)ch, 0, (int)bits, is_float);
            r0 = ch > 1u ? sfx_smp(data, i0, (int)ch, 1, (int)bits, is_float) : l0;
            r1 = ch > 1u ? sfx_smp(data, i1, (int)ch, 1, (int)bits, is_float) : l1;
            l = l0 + (l1 - l0) * fr;
            r = r0 + (r1 - r0) * fr;
            l = l > 1.0f ? 1.0f : l < -1.0f ? -1.0f : l;
            r = r > 1.0f ? 1.0f : r < -1.0f ? -1.0f : r;
            pcm[i * 2] = (int16_t)(l * 32767.0f);
            pcm[i * 2 + 1] = (int16_t)(r * 32767.0f);
        }
        out->pcm = pcm;
        out->frames = n_out;
        ok = 1;
    }
    free(b);
    return ok;
}

static void sfx_scan_dir(int pool, const char *dir)
{
    char pat[MAX_PATH + 8], path[MAX_PATH * 2 + 8];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    snprintf(pat, sizeof pat, "%s\\*.wav", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (s_sp[pool].n >= SFX_MAXCLIPS)
            break;
        snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
        if (sfx_load_wav(path, &s_sp[pool].c[s_sp[pool].n]))
            s_sp[pool].n++;
        else
            fprintf(stderr, "[PAIN] %s: not a plain PCM / float WAV, skipped\n", path);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* mods\sounds\<sub> and mods\<pack>\sounds\<sub> */
static void sfx_scan_pool(int pool, const char *sub)
{
    const char *e = getenv("RECOMP_MODS"), *d = getenv("RECOMP_MODS_DIR");
    char root[MAX_PATH], path[MAX_PATH * 2 + 8], pat[MAX_PATH + 8];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    if (e && e[0] == '0')
        return;
    snprintf(root, sizeof root, "%s", d && d[0] ? d : "mods");
    snprintf(path, sizeof path, "%s\\sounds\\%s", root, sub);
    sfx_scan_dir(pool, path);
    snprintf(pat, sizeof pat, "%s\\*", root);
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') {
                snprintf(path, sizeof path, "%s\\%s\\sounds\\%s", root, fd.cFileName, sub);
                sfx_scan_dir(pool, path);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

static void sfx_load_all(void)
{
    s_sfx_loaded = 1;
    srand((unsigned)GetTickCount());
    sfx_scan_pool(SP_PLAYER, "pain\\player");
    sfx_scan_pool(SP_SOLDIER, "pain\\soldier");
    sfx_scan_pool(SP_DEATH, "pain\\death");
    sfx_scan_pool(SP_BREATH, "breath");
    sfx_scan_pool(SP_HOLD, "holdbreath");
    sfx_scan_pool(SP_GASP, "holdbreath\\gasp");
    sfx_scan_pool(SP_WHIZ, "whiz");
    fprintf(stderr, "[HOLDBREATH] files: %d hold (mods\\recomp\\sounds\\holdbreath), %d gasp (mods\\recomp\\sounds\\holdbreath\\gasp)\n", s_sp[SP_HOLD].n, s_sp[SP_GASP].n);
    fprintf(stderr, "[PAIN] files: %d player, %d soldier, %d death (mods\\recomp\\sounds\\pain\\player | soldier | death); [BREATH] %d file(s) in mods\\recomp\\sounds\\breath\n",
            s_sp[SP_PLAYER].n, s_sp[SP_SOLDIER].n, s_sp[SP_DEATH].n, s_sp[SP_BREATH].n);
}

static int sfx_play_pool(int pool, float vol)
{
    SfxPool *p = &s_sp[pool];
    int k;

    if (!p->n)
        return 0;
    k = rand() % p->n;
    if (p->n > 1 && k == p->last)
        k = (k + 1 + rand() % (p->n - 1)) % p->n;        /* never the same clip twice in a row */
    p->last = k;
    return xa2_sfx_play(p->c[k].pcm, p->c[k].frames, vol, 0.0f, 0) != 0;
}

/* like sfx_play_pool but returns the voice handle (to stop it early), 0 when nothing played */
static int sfx_play_pool_h(int pool, float vol)
{
    SfxPool *p = &s_sp[pool];
    int k;

    if (!p->n)
        return 0;
    k = rand() % p->n;
    if (p->n > 1 && k == p->last)
        k = (k + 1 + rand() % (p->n - 1)) % p->n;
    p->last = k;
    return xa2_sfx_play(p->c[k].pcm, p->c[k].frames, vol, 0.0f, 0);
}

/* HEAL ANIMATION sounds (heal_anim.c): mods\recomp\heal\sounds\bandage | stab | grunt \*.wav, one picked at random (several files = variety).
 * which 0 = the gauze winding, 1 = the needle going in, 2 = the soldier's muffled grunt. Returns the voice handle (0 = nothing played). */
static int s_heal_snd_loaded;
int game_heal_snd_play(int which)
{
    static const char *const sub[3] = { "bandage", "stab", "grunt" };
    const char *d = getenv("RECOMP_MODS_DIR");
    if (!s_sfx_loaded)
        sfx_load_all();
    if (!s_heal_snd_loaded) {
        char dir[MAX_PATH * 2];
        int k;
        s_heal_snd_loaded = 1;
        for (k = 0; k < 3; k++) {
            snprintf(dir, sizeof dir, "%s\\recomp\\heal\\sounds\\%s", d && d[0] ? d : "mods", sub[k]);
            sfx_scan_dir(SP_HBAND + k, dir);
        }
        fprintf(stderr, "[HEALSND] files: %d bandage, %d stab, %d grunt (mods\\recomp\\heal\\sounds)\n", s_sp[SP_HBAND].n, s_sp[SP_HSTAB].n, s_sp[SP_HGRUNT].n);
    }
    if (which < 0 || which > 2)
        return 0;
    return sfx_play_pool_h(SP_HBAND + which, 1.0f);
}
void game_heal_snd_stop(int handle) { if (handle) xa2_sfx_stop(handle); }

/* ---- settings ---- */
static int s_pain_on = -1, s_pain_vol = -1, s_sway_on = -1, s_sway_str = -1, s_br_on = -1, s_br_vol = -1, s_snip = 3, s_snrec = 3;

static void sfx_cfg(void)
{
    const char *e;
    if (s_pain_on >= 0)
        return;
    e = getenv("RECOMP_PAIN_SOUNDS");
    s_pain_on = !(e && e[0] == '0');
    e = getenv("RECOMP_PAIN_VOLUME");
    s_pain_vol = e && e[0] ? atoi(e) : 80;
    s_pain_vol = s_pain_vol < 10 ? 10 : s_pain_vol > 100 ? 100 : s_pain_vol;
    e = getenv("RECOMP_SCOPE_SWAY");
    s_sway_on = !(e && e[0] == '0');
    e = getenv("RECOMP_SCOPE_SWAY_STRENGTH");
    s_sway_str = e && e[0] ? atoi(e) : 3;
    s_sway_str = s_sway_str < 1 ? 1 : s_sway_str > 5 ? 5 : s_sway_str;
    s_snip = 4;      /* sniper sway strength: fixed, no setting */
    s_snrec = 5;     /* sniper recoil strength: fixed, no setting */
    e = getenv("RECOMP_BREATH");
    s_br_on = !(e && e[0] == '0');
    e = getenv("RECOMP_BREATH_VOLUME");
    s_br_vol = e && e[0] ? atoi(e) : 70;
    s_br_vol = s_br_vol < 10 ? 10 : s_br_vol > 100 ? 100 : s_br_vol;
}
int  game_breath_get(void)          { sfx_cfg(); return s_br_on; }
void game_breath_set(int on)        { sfx_cfg(); s_br_on = on ? 1 : 0; }
int  game_breathvol_get(void)       { sfx_cfg(); return s_br_vol; }
void game_breathvol_set(int v)      { sfx_cfg(); s_br_vol = v < 10 ? 10 : v > 100 ? 100 : v; }
int  game_pain_get(void)            { sfx_cfg(); return s_pain_on; }
void game_pain_set(int on)          { sfx_cfg(); s_pain_on = on ? 1 : 0; }
int  game_painvol_get(void)         { sfx_cfg(); return s_pain_vol; }
void game_painvol_set(int v)        { sfx_cfg(); s_pain_vol = v < 10 ? 10 : v > 100 ? 100 : v; }
int  game_sway_get(void)            { sfx_cfg(); return s_sway_on; }
void game_sway_set(int on)          { sfx_cfg(); s_sway_on = on ? 1 : 0; }
int  game_swaystr_get(void)         { sfx_cfg(); return s_sway_str; }
void game_swaystr_set(int v)        { sfx_cfg(); s_sway_str = v < 1 ? 1 : v > 5 ? 5 : v; }

/* ---- breathing (called every frame from sprint_apply with the sprint state) ----
 * Starts after about 1.5 s of continuous sprinting, goes on while the player is worn out (the stamina is spent and has not
 * recovered to half), and fades out over 0.6 s when that ends. One clip of mods\recomp\sounds\breath at a time, chosen at random and
 * never the same twice in a row; when a clip ends and the breathing is still wanted, the next one follows. */
static float s_br_run_t, s_br_vol_now;

void game_breath_stop(void)
{
    if (s_br_vol_now > 0.0f || xa2_sfx_breath_busy()) {
        xa2_sfx_breath_stop();
        s_br_vol_now = 0.0f;
    }
    s_br_run_t = 0.0f;
}

void game_breath_tick(int running, int tired, float dt)
{
    int want;
    float target, base;

    if (s_br_on < 0)
        sfx_cfg();
    if (!s_sfx_loaded)
        sfx_load_all();
    if (!s_br_on || !s_sp[SP_BREATH].n || recomp_menu_up()) {
        if (s_br_vol_now > 0.0f)
            game_breath_stop();
        return;
    }
    s_br_run_t = running ? s_br_run_t + dt : 0.0f;
    want = s_br_run_t >= 1.5f || tired;
    target = want ? 1.0f : 0.0f;
    if (s_br_vol_now < target) {
        s_br_vol_now += dt / 0.4f;
        if (s_br_vol_now > target) s_br_vol_now = target;
    } else if (s_br_vol_now > target) {
        s_br_vol_now -= dt / 0.6f;
        if (s_br_vol_now < target) s_br_vol_now = target;
    }
    base = (float)s_br_vol / 100.0f;
    if (want && !xa2_sfx_breath_busy()) {
        SfxPool *p = &s_sp[SP_BREATH];
        int k = rand() % p->n;
        if (p->n > 1 && k == p->last)
            k = (k + 1 + rand() % (p->n - 1)) % p->n;
        p->last = k;
        xa2_sfx_breath_play(p->c[k].pcm, p->c[k].frames, s_br_vol_now * base);
        return;
    }
    if (s_br_vol_now > 0.0f)
        xa2_sfx_breath_volume(s_br_vol_now * base);
    else if (xa2_sfx_breath_busy())
        game_breath_stop();                                         /* faded out: cut the rest of the clip */
}

/* ---- soldier hits (queued by game_meter_add, played from the per-frame poll) ---- */
static struct { uint32_t victim; int death; } s_pq[8];
static int s_pqn;
static struct { uint32_t victim; DWORD t; } s_pcd[16];             /* last pain per victim */
/* the pain clips still sounding (2 to 3.6 s long): one that belongs to a soldier who has since fallen (dead, or down and dying with health above 0)
 * is cut at once, it must not go on over his body */
static struct { uint32_t victim; int h; DWORD t; } s_pv[8];

/* dead (team 19, state 3, health gone), or down and dying (state 2) once the clip has been sounding for 0.35 s: the hit that put him down
 * keeps its sound for that long */
static int pain_victim_down(uint32_t v, int age_ms)
{
    uint32_t tm = 0, st = 0;
    float hp = 1.0f;
    if ((dm_rd(v + 0xD8u, &tm) && tm == 19u) || (dm_rdf(v + 0x2C60u + 0x9Cu, &hp) && hp <= 0.0f))
        return 1;
    if (dm_rd(v + 0x2C60u + 0x88u, &st) && (st == 3u || (st == 2u && age_ms > 350)))
        return 1;
    return 0;
}

static void pain_voice_stop(uint32_t v)
{
    int k;
    for (k = 0; k < 8; k++) {
        if (s_pv[k].h && s_pv[k].victim == v) {
            xa2_sfx_stop(s_pv[k].h);
            s_pv[k].h = 0;
        }
    }
}

static void pain_voices_poll(DWORD now)
{
    int k;
    for (k = 0; k < 8; k++) {
        if (!s_pv[k].h)
            continue;
        if ((int)(now - s_pv[k].t) > 4000)
            s_pv[k].h = 0;                                          /* the longest clip is over by now */
        else if (pain_victim_down(s_pv[k].victim, (int)(now - s_pv[k].t))) {
            xa2_sfx_stop(s_pv[k].h);
            s_pv[k].h = 0;
        }
    }
}

void game_pain_event(uint32_t victim, int death)
{
    if (s_pain_on < 0)
        sfx_cfg();
    if (!s_pain_on || s_pqn >= 8)
        return;
    s_pq[s_pqn].victim = victim;
    s_pq[s_pqn].death = death;
    s_pqn++;
}

/* quieter the farther the soldier is; 0.6 when a position cannot be read */
static float pain_gain(uint32_t victim)
{
    uint32_t pc = lan_local_actor(game_pc_get());
    float a[3], b[3], d, g;
    int i;

    if (pc < 0x80000000u)
        return 0.6f;
    for (i = 0; i < 3; i++) {
        if (!dm_rdf(pc + 0x90u + 4u * (uint32_t)i, &a[i]) || !dm_rdf(victim + 0x90u + 4u * (uint32_t)i, &b[i]) ||
            !(fabsf(a[i]) < 1e5f) || !(fabsf(b[i]) < 1e5f))
            return 0.6f;
    }
    d = sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
    if (g_lan_listener && d >= 45.f) return 0.f;
    g = 1.15f - d / 45.0f;
    return g < 0.12f ? 0.12f : g > 1.0f ? 1.0f : g;
}

/* the player's health: updated every poll; the peak seen stands in for the maximum (the game reads it through a vtable slot) */
static float s_hp, s_peak, s_hp_prev, s_hp_drop;
static uint32_t s_hp_pc;
extern void nv2a_gpu_weapon_trigger(int kind, float strength);   /* nv2a_gpu.c: blood on the first-person weapon and hands */

/* Invincible puts the health back to the maximum on every look-update, before this poll can see it fall: the cheat reports the damage
 * it just undid here, so the blood on the screen / gun / floor and the pain sound still come. */
static volatile float s_god_drop;
void game_pain_god_drop(float d)
{
    if (d > 0.5f)
        s_god_drop += d;
}

static void hp_update(uint32_t pc, int *dropped)
{
    float hp;
    *dropped = 0;
    if (s_god_drop > 0.5f) {
        *dropped = 1;
        s_hp_drop = s_god_drop;
    }
    s_god_drop = 0.0f;
    if (pc < 0x80000000u || !dm_rdf(pc + 0x3B0u, &hp) || !(hp > -1000.0f) || !(hp < 100000.0f))
        return;
    if (g_lan_listener && s_hp_pc && s_hp_prev <= 0.f && hp > 0.f) {
        extern void recomp_screenfx_respawn(void);
        extern void nv2a_gpu_weapon_clean(void);
        recomp_screenfx_respawn();
        nv2a_gpu_weapon_clean();
    }
    if (pc != s_hp_pc) {
        s_hp_pc = pc;
        s_peak = s_hp_prev = hp;
    } else {
        if (hp < s_hp_prev - 0.5f) {
            *dropped = 1;
            s_hp_drop = s_hp_prev - hp;
        }
        s_hp_prev = hp;
    }
    if (hp > s_peak)
        s_peak = hp;
    s_hp = hp;
}

static float sfx_hp_max(void);
void game_pain_poll(void)
{
    static DWORD last_play, last_player;
    uint32_t pc = lan_local_actor(game_pc_get());
    DWORD now = GetTickCount();
    int i, dropped, up;
    float vol;
    static int logged;

    hp_update(pc, &dropped);
    if (pc >= 0x80000000u) {                                         /* the health left keeps the screen blood level (layered blood, screen_fx.c) */
        extern void recomp_screenfx_hp(float);
        float mx = sfx_hp_max();
        recomp_screenfx_hp(mx > 1.0f ? s_hp / mx : 1.0f);
    }
    if (dropped) { extern void game_tp_hit(void); game_tp_hit(); }
    if (dropped) {                                                  /* the player was hit: blood spots on the gun and hands (its own switch: Weapon lighting) */
        float m = s_peak > 20.0f ? s_peak : 100.0f;
        nv2a_gpu_weapon_trigger(0, 0.3f + 2.0f * s_hp_drop / m);
        { extern void game_stain_player_hurt(float, float); game_stain_player_hurt(s_hp_drop, m); }   /* BLOOD-STAIN */
    }
    sfx_cfg();
    up = recomp_menu_up();
    if (!s_sfx_loaded)
        sfx_load_all();
    if (up)
        game_breath_stop();                                         /* Recomp Settings is open: no breathing under it */
    if (!s_pain_on || up) {
        s_pqn = 0;
        return;
    }
    vol = (float)s_pain_vol / 100.0f;
    pain_voices_poll(now);
    for (i = 0; i < s_pqn; i++) {
        uint32_t v = s_pq[i].victim;
        int death = s_pq[i].death, k, slot = -1, pool;
        float g;
        if (!death) {
            {   /* he may have died since the hit was queued: a dead body (team 19, or health gone) makes no sound */
                uint32_t tm = 0, st = 0;
                float hp = 1.0f;
                if ((dm_rd(v + 0xD8u, &tm) && tm == 19u) || (dm_rd(v + 0x2C60u + 0x88u, &st) && st == 3u) || (dm_rdf(v + 0x2C60u + 0x9Cu, &hp) && hp <= 0.0f))
                    continue;
            }
            for (k = 0; k < 16; k++) {
                if (s_pcd[k].victim == v) { slot = k; break; }
            }
            if (slot >= 0 && (int)(now - s_pcd[slot].t) < 350)
                continue;                                          /* machine-gun fire: one sound per soldier per 350 ms */
            if ((int)(now - last_play) < 70)
                continue;
            if (slot < 0) {
                for (k = 0; k < 16; k++)
                    if (!s_pcd[k].victim || (int)(now - s_pcd[k].t) > 5000) { slot = k; break; }
                if (slot < 0)
                    slot = (int)(now & 15u);
            }
            s_pcd[slot].victim = v;
            s_pcd[slot].t = now;
        }
        if (death) {                                               /* screams were too many and too repeated: one in three kills, never two within 4 s */
            static DWORD last_death;
            if ((int)(now - last_death) < 4000 || rand() % 3 != 0)
                continue;
            last_death = now;
        }
        g = pain_gain(v);
        pool = death && s_sp[SP_DEATH].n ? SP_DEATH : SP_SOLDIER;
        if (death)
            pain_voice_stop(v);                                    /* the killing hit: the earlier pain clip makes room for the scream */
        {
            int h = sfx_play_pool_h(pool, vol * g), q, oldest = 0;
            if (h) {
                last_play = now;
                if (!death) {
                    for (q = 0; q < 8; q++) {
                        if (!s_pv[q].h) { oldest = q; break; }
                        if ((int)(s_pv[q].t - s_pv[oldest].t) < 0) oldest = q;
                    }
                    s_pv[oldest].victim = v; s_pv[oldest].h = h; s_pv[oldest].t = now;
                }
            }
        }
        if (logged < 16 || getenv("RECOMP_DECAP_LOG")) {
            logged++;
            fprintf(stderr, "[PAIN] t=%lu soldier %08X %s gain %.2f -> %s\n", (unsigned long)GetTickCount(), v, death ? "killed" : "hit", (double)g,
                    s_sp[pool].n ? "played" : "no files");
        }
    }
    s_pqn = 0;
    if (dropped && (int)(now - last_player) > 500) {
        last_player = now;
        sfx_play_pool(SP_PLAYER, vol);
        if (logged < 16) {
            logged++;
            fprintf(stderr, "[PAIN] player hurt, health %g of %g -> %s\n", (double)s_hp, (double)s_peak,
                    s_sp[SP_PLAYER].n ? "played" : "no files");
        }
    }
}

/* ---- scope sway (see the file header) ---- */
extern volatile int g_mkb_aim_held;                  /* mkb_input.c: the Aim button (left trigger / right mouse) is down */
extern float game_view_fov_deg(void);                /* recomp_manual.c */

/* the player's maximum health: the difficulty's entry of the max-health table (Green / Veteran / Elite / Hero = 0x3764B0..BC,
 * difficulty index at [[0x3888C0] + 0xE70]); the highest health seen when that cannot be read */
static float sfx_hp_max(void)
{
    uint32_t base = 0, diff = 99;
    float mx = 0.0f;
    if (dm_rd(0x3888C0u, &base) && base >= 0x100000u && base < 0x8000000u && dm_rd(base + 0xE70u, &diff) && diff <= 3u &&
        dm_rdf(0x3764B0u + 4u * diff, &mx) && mx > 1.0f && mx < 100000.0f)
        return mx;
    return s_peak;
}

/* WALK SHAKE: walking with Aim held (the game's own aim walk is off; game_patches.c keeps the stick, "Walk in scope") bobs the
 * view with the steps, a gentle vertical bounce at two a second and half as much side to side, through the same yaw / pitch
 * deltas as the scope sway, so the bullets follow the view. Always on while "Walk in scope" is on (no setting of its own). */
extern volatile DWORD g_aim_walk_ms;                 /* game_patches.c */
extern int game_scopewalk_get(void);

static void walk_shake_take(float *dyaw, float *dpitch)
{
    static LARGE_INTEGER freq, last;
    static float env, phase, py, pp;
    LARGE_INTEGER now;
    double dt;
    int active;
    float amp, zs, fv, yy, ppos;

    *dyaw = 0.0f;
    *dpitch = 0.0f;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart : 0.0;
    last = now;
    if (dt > 0.1)
        dt = 0.1;
    active = game_scopewalk_get() && (g_mkb_aim_held || game_scope_up()) && (GetTickCount() - g_aim_walk_ms) < 150u;
    if (!active && env == 0.0f && py == 0.0f && pp == 0.0f)
        return;
    if (active) {
        env += (float)(dt / 0.15);
        if (env > 1.0f) env = 1.0f;
    } else {
        env -= (float)(dt / 0.25);
        if (env < 0.0f) env = 0.0f;
    }
    phase += (float)(dt * 6.2831853 * 1.0);          /* one lateral cycle a second = two steps a second */
    if (phase > 6.2831853f) phase -= 6.2831853f;
    zs = game_zoom_scale();
    fv = game_view_fov_deg() / 35.0f;
    amp = 0.0045f * (zs > 0.2f ? zs : 0.2f) * (fv < 1.0f ? 1.0f : fv > 2.0f ? 2.0f : fv);   /* radians: about a quarter of a degree */
    ppos = env * amp * sinf(2.0f * phase);
    yy = env * amp * 0.6f * sinf(phase + 0.6f);
    *dyaw = yy - py;
    *dpitch = ppos - pp;
    py = yy;
    pp = ppos;
}

/* RELOAD MOVE: while the aim reload runs (game_patches.c aimreload_poll, 1.5 s) the view moves like a soldier handling the
 * gun, not like a walk: the view dips and turns a little toward the magazine as it comes out (0.1-0.3), a short knock as
 * the new one is pushed in (0.5), a small lift and twist as the bolt / charging handle is worked (0.8), and settles back
 * to where it was. Slow movements, no steady rhythm. Same yaw / pitch deltas as the sway, so the bullets follow the view. */
extern float game_aimreload_progress(void);          /* game_patches.c */
static float rl_bump(float x, float c, float w)
{
    float d = (x - c) / w;
    return expf(-d * d);
}
static void reload_move_take(float *dyaw, float *dpitch)
{
    static float py, pp;
    float p = game_aimreload_progress(), yy = 0.0f, ppos = 0.0f, amp, zs, fv, win;

    *dyaw = 0.0f;
    *dpitch = 0.0f;
    if (p < 0.0f && py == 0.0f && pp == 0.0f)
        return;
    if (p >= 0.0f) {
        zs = game_zoom_scale();
        fv = game_view_fov_deg() / 35.0f;
        amp = 0.010f * (zs > 0.2f ? zs : 0.2f) * (fv < 1.0f ? 1.0f : fv > 2.0f ? 2.0f : fv);   /* radians: about 0.6 degree at the main dip */
        win = p < 0.06f ? p / 0.06f : p > 0.94f ? (1.0f - p) / 0.06f : 1.0f;                  /* starts and ends at rest */
        win = win * win * (3.0f - 2.0f * win);
        ppos = -1.00f * rl_bump(p, 0.20f, 0.12f)         /* the view drops as the magazine comes out */
               - 0.85f * rl_bump(p, 0.52f, 0.035f)       /* the knock of the new magazine going in */
               + 0.55f * rl_bump(p, 0.80f, 0.06f);       /* the lift as the bolt is worked */
        yy = 0.70f * rl_bump(p, 0.22f, 0.13f)            /* a turn toward the magazine */
             - 0.55f * rl_bump(p, 0.52f, 0.04f)          /* sideways kick with the knock */
             - 0.40f * rl_bump(p, 0.80f, 0.06f);         /* a twist back with the bolt */
        ppos *= amp * win;
        yy *= amp * win;
    } else {                                              /* ended early (weapon change): settle back */
        ppos = pp * 0.8f;
        yy = py * 0.8f;
        if (fabsf(ppos) < 1e-5f) ppos = 0.0f;
        if (fabsf(yy) < 1e-5f) yy = 0.0f;
    }
    *dyaw = yy - py;
    *dpitch = ppos - pp;
    py = yy;
    pp = ppos;
}

/* SNIPER SWAY + HOLD BREATH: with a sniper rifle's scope up the aim never rests: a slow breathing wave (up and down, about
 * four seconds a breath) with a wandering sideways drift and a faint heartbeat. The hold-breath button (R3 on the pad, the
 * breath key on the keyboard, mkb_breath_held) steadies it almost fully while the held air lasts (6 s). When it runs out
 * the player gasps: a stronger wave for a moment, and the button does nothing until the air has filled again (7 s). A button
 * released early lets the air refill (5 s) and can be used again once a fifth of it is back. Only a sniper's scope: iron
 * sights and every other gun's aim are untouched. Same yaw / pitch deltas as the other sways, so the bullets follow the view. */
extern int mkb_breath_held(void);                    /* mkb_input.c */
extern int game_held_weapon_sniper(void);            /* recomp_manual.c: GewehrScoped, EnfieldScoped, M1Scoped (M1C), MNVP (Mosin PU) only */
extern volatile int g_mkb_sniper_scoped;
static void sniper_sway_take(float *dyaw, float *dpitch)
{
    static LARGE_INTEGER freq, last;
    static float air = 1.0f, env = 1.0f, open, gasp, py, pp;
    static int exhausted, was_held, hold_h;
    LARGE_INTEGER now;
    double t, dt;
    int active, held, gasp_now = 0;
    float amp, zs, fv, target, yy, ppos, k;

    *dyaw = 0.0f;
    *dpitch = 0.0f;
    sfx_cfg();
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    t = (double)now.QuadPart / (double)freq.QuadPart;
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart : 0.0;
    last = now;
    if (dt > 0.1)
        dt = 0.1;
    active = s_snip > 0 && g_mkb_sniper_scoped && game_scope_up();
    held = active && !exhausted && mkb_breath_held() && (was_held || air > 0.2f);
    if (!active && open == 0.0f && py == 0.0f && pp == 0.0f && air >= 1.0f && !exhausted)
        return;
    if (held) {
        air -= (float)(dt / 6.0);
        if (air <= 0.0f) {
            air = 0.0f;
            exhausted = 1;
            gasp = 1.0f;
            gasp_now = 1;
            held = 0;
            fprintf(stderr, "[HOLDBREATH] out of air: gasp, button locked until the air is full\n");
        }
    } else {
        air += (float)(dt / (exhausted ? 7.0 : 5.0));
        if (air >= 1.0f) {
            air = 1.0f;
            if (exhausted)
                fprintf(stderr, "[HOLDBREATH] air full again\n");
            exhausted = 0;
        }
    }
    if (held != was_held) {
        static int logged;
        if (logged < 12) {
            logged++;
            fprintf(stderr, "[HOLDBREATH] %s (air %.2f)\n", held ? "hold" : "release", (double)air);
        }
        was_held = held;
        if (!s_sfx_loaded)
            sfx_load_all();
        if (held) {                                              /* the held breath: mods\recomp\sounds\holdbreath\*.wav */
            hold_h = sfx_play_pool_h(SP_HOLD, (float)s_br_vol / 100.0f);
        } else if (hold_h) {                                     /* released: the clip ends with the breath */
            xa2_sfx_stop(hold_h);
            hold_h = 0;
        }
    }
    if (gasp_now) {                                              /* out of air: mods\recomp\sounds\holdbreath\gasp\*.wav */
        if (!s_sfx_loaded)
            sfx_load_all();
        if (hold_h) {
            xa2_sfx_stop(hold_h);
            hold_h = 0;
        }
        sfx_play_pool_h(SP_GASP, (float)s_br_vol / 100.0f);
    }
    gasp -= (float)(dt / 2.5);
    if (gasp < 0.0f) gasp = 0.0f;
    target = held ? 0.06f : 1.0f + 0.9f * gasp;
    k = (float)(dt / (held ? 0.25 : 0.2));
    env += (target - env) * (k > 1.0f ? 1.0f : k);
    open += (float)((active ? 1.0 : -1.0) * dt / 0.3);
    open = open < 0.0f ? 0.0f : open > 1.0f ? 1.0f : open;
    zs = game_zoom_scale();                                        /* a closer zoom needs a smaller turn for the same shake on screen */
    fv = game_view_fov_deg() / 35.0f;
    amp = 0.0030f * (float)s_snip * (zs > 0.2f ? zs : 0.2f) * (fv < 1.0f ? 1.0f : fv > 2.0f ? 2.0f : fv) * env * open;   /* radians: strength 3 = about half a degree */
    yy = amp * (float)(0.80 * sin(6.2831853 * 0.21 * t) + 0.45 * sin(6.2831853 * 0.63 * t + 1.1));
    ppos = amp * (float)(sin(6.2831853 * 0.24 * t + 0.5) + 0.30 * sin(6.2831853 * 1.25 * t));
    if (!active && open == 0.0f) {
        yy = 0.0f;
        ppos = 0.0f;
    }
    *dyaw = yy - py;
    *dpitch = ppos - pp;
    py = yy;
    pp = ppos;
}

/* SNIPER RECOIL: every bullet the player fires with a sniper rifle in the hands (game_patches.c counts them as the bullets are
 * made) kicks the view up and a little to a random side, fast (about 40 ms), then it settles back over a third of a second.
 * Strength 1..5 (ini sniper_recoil, 0 = off): 3 is about 0.8 degree in a scope, twice that in the wide view. Positive pitch
 * is up (like the reload move). Same yaw / pitch deltas as the sways, so the next bullet goes where the view went. */
static void sniper_kick_take(float *dyaw, float *dpitch)
{
    static LARGE_INTEGER freq, last;
    static unsigned seen;
    static float tgt_p, tgt_y, cur_p, cur_y, py, pp;
    static int init;
    LARGE_INTEGER now;
    double dt;
    float amp, zs, fv, k, np, ny;
    unsigned shots = s_player_shots;

    *dyaw = 0.0f;
    *dpitch = 0.0f;
    sfx_cfg();
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart : 0.0;
    last = now;
    if (dt > 0.1)
        dt = 0.1;
    if (!init) {
        init = 1;
        seen = shots;
    }
    if (shots != seen) {
        int n = (int)(shots - seen);
        seen = shots;
        if (s_snrec > 0 && n > 0 && n < 4 && game_held_weapon_sniper()) {
            zs = game_zoom_scale();
            fv = game_view_fov_deg() / 35.0f;
            amp = 0.0045f * (float)s_snrec * (zs > 0.2f ? zs : 0.2f) * (fv < 1.0f ? 1.0f : fv > 2.0f ? 2.0f : fv);
            tgt_p += amp;
            tgt_y += amp * 0.25f * ((rand() & 1) ? 1.0f : -1.0f) * (0.5f + 0.5f * (float)(rand() & 255) / 255.0f);
            {
                static int logged;
                if (logged < 6) {
                    logged++;
                    fprintf(stderr, "[SNIPERKICK] shot: kick %.2f deg up (strength %d, zoom %.2f, fov %.1f)\n", (double)(amp * 57.2958f),
                            s_snrec, (double)zs, (double)game_view_fov_deg());
                }
            }
        }
    }
    if (tgt_p == 0.0f && tgt_y == 0.0f && cur_p == 0.0f && cur_y == 0.0f)
        return;
    k = (float)(dt / 0.04);
    k = k > 1.0f ? 1.0f : k;
    cur_p += (tgt_p - cur_p) * k;                       /* the view chases the kick fast ... */
    cur_y += (tgt_y - cur_y) * k;
    k = (float)exp(-dt / 0.30);                         /* ... while the kick itself dies away */
    tgt_p *= k;
    tgt_y *= k;
    if (fabsf(tgt_p) < 1e-6f && fabsf(cur_p) < 1e-6f) { tgt_p = 0.0f; cur_p = 0.0f; }
    if (fabsf(tgt_y) < 1e-6f && fabsf(cur_y) < 1e-6f) { tgt_y = 0.0f; cur_y = 0.0f; }
    np = cur_p;
    ny = cur_y;
    *dpitch = np - pp;
    *dyaw = ny - py;
    pp = np;
    py = ny;
}

static void sway_lowhp_take(float *dyaw, float *dpitch);
void game_sway_take(float *dyaw, float *dpitch)
{
    float wy, wp, ry, rp, sy, sp, ky, kp;
    sway_lowhp_take(dyaw, dpitch);
    walk_shake_take(&wy, &wp);
    reload_move_take(&ry, &rp);
    sniper_sway_take(&sy, &sp);
    sniper_kick_take(&ky, &kp);
    *dyaw += wy + ry + sy + ky;
    *dpitch += wp + rp + sp + kp;
}

static void sway_lowhp_take(float *dyaw, float *dpitch)
{
    static LARGE_INTEGER freq, last;
    static float env, py, pp;
    LARGE_INTEGER now;
    double t, dt;
    int active;
    float amp, zs, pos_y, pos_p, target;

    *dyaw = 0.0f;
    *dpitch = 0.0f;
    sfx_cfg();
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    t = (double)now.QuadPart / (double)freq.QuadPart;
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart : 0.0;
    last = now;
    if (dt > 0.1)
        dt = 0.1;
    /* aiming = a scope is up (the game's fov under 60) or the Aim button is held: pistols and SMGs have no scope, their
     * aim does not change the fov, so the button is what tells; low health = under a quarter of the maximum */
    active = s_sway_on && (game_scope_up() || g_mkb_aim_held);
    if (active) {
        float mx = sfx_hp_max();
        active = mx > 1.0f && s_hp > 0.0f && s_hp / mx < 0.25f;
    }
    if (!active && env == 0.0f && py == 0.0f && pp == 0.0f)
        return;
    target = active ? 1.0f : 0.0f;
    if (env < target) {
        env += (float)(dt / 0.35);
        if (env > target) env = target;
    } else if (env > target) {
        env -= (float)(dt / 0.35);
        if (env < target) env = target;
    }
    zs = game_zoom_scale();                                        /* a closer zoom needs a smaller turn for the same shake on screen */
    amp = 0.0035f * (float)s_sway_str * (zs > 0.2f ? zs : 0.2f);   /* radians: strength 3 = about 0.6 degrees */
    {   /* a wide view (no scope) shows the same angle much smaller: up to twice as much there */
        float fv = game_view_fov_deg() / 35.0f;
        amp *= fv < 1.0f ? 1.0f : fv > 2.0f ? 2.0f : fv;
    }
    pos_y = env * amp * (float)(sin(6.2831853 * 0.37 * t) + 0.35 * sin(6.2831853 * 0.91 * t + 1.3));
    pos_p = env * amp * 0.7f * (float)(sin(6.2831853 * 0.53 * t + 0.8) + 0.30 * sin(6.2831853 * 1.10 * t));
    *dyaw = pos_y - py;
    *dpitch = pos_p - pp;
    py = pos_y;
    pp = pos_p;
}

/* ---- BULLET WHIZ (near miss) ----
 * An enemy bullet that passes the player's head without hitting makes the sound of films: a sharp supersonic crack (the shock wave, a few
 * milliseconds of broadband snap) followed by a short "zip" that falls in pitch (the Doppler drop as the bullet goes past). The sounds are
 * SYNTHESISED here, 12 variants that differ in length, start / end pitch and noise, so nothing is repeated; WAV files in mods\recomp\sounds\whiz
 * replace them when present. The detection is in game_patches.c (whiz_note / whiz_tick); this is only the voice.
 * Level 0 Off, 1 Low, 2 Medium (default), 3 High. RECOMP_WHIZ (ini whiz). Plays through the XAudio2 effect voices with a left / right balance. */
#define WZ_N 12
static SfxClip s_wz[WZ_N];
static int     s_wz_ready, s_wz_last = -1, s_whiz_lv = -1;
static unsigned s_wz_rng = 2463534242u;
static float wz_rand(void)
{
    s_wz_rng ^= s_wz_rng << 13; s_wz_rng ^= s_wz_rng >> 17; s_wz_rng ^= s_wz_rng << 5;
    return (float)(s_wz_rng >> 8) / 8388608.0f - 1.0f;
}
static void wz_make(SfxClip *c, int k)
{
    float dur = 0.15f + 0.013f * (float)(k % 5);                    /* 0.15 .. 0.20 s */
    float f0 = 5200.0f + 380.0f * (float)(k % 4);                   /* the zip starts here ... */
    float f1 = 1500.0f + 210.0f * (float)((k * 3) % 5);             /* ... and falls to here (Doppler) */
    float tau = 0.040f + 0.007f * (float)(k % 3);
    int n = (int)(dur * (float)SFX_RATE), i;
    int16_t *pcm = (int16_t *)malloc((size_t)n * 4u);
    float *x = (float *)malloc((size_t)n * sizeof(float));
    float phase = 0.0f, low = 0.0f, band = 0.0f, prev = 0.0f, pk = 0.0001f;
    if (!pcm || !x) { free(pcm); free(x); return; }
    for (i = 0; i < n; i++) {
        float t = (float)i / (float)SFX_RATE, f = f1 + (f0 - f1) * expf(-t / tau), nz = wz_rand(), high, fc, env, body, d, crack;
        phase += 6.2831853f * f / (float)SFX_RATE;
        fc = 2.0f * sinf(3.14159265f * (f < 11000.0f ? f : 11000.0f) / (float)SFX_RATE);
        low += fc * band;                                           /* state-variable band-pass on white noise, centre = the falling pitch */
        high = nz - low - 0.30f * band;
        band += fc * high;
        env = (1.0f - expf(-t / 0.0012f)) * expf(-t / (dur * 0.26f));
        body = (1.9f * band + 0.55f * (sinf(phase) + 0.22f * sinf(2.0f * phase))) * env;
        d = nz - prev; prev = nz;                                   /* a differentiated noise burst = the crack */
        crack = d * 1.1f * expf(-t / (0.0014f + 0.0003f * (float)(k % 3)));
        x[i] = body * 0.55f + crack;
        if (i > n - 400) x[i] *= (float)(n - i) / 400.0f;           /* no click at the end */
        if (fabsf(x[i]) > pk) pk = fabsf(x[i]);
    }
    for (i = 0; i < n; i++) {
        int16_t s = (int16_t)(x[i] / pk * 0.80f * 32767.0f);
        pcm[i * 2] = s; pcm[i * 2 + 1] = s;
    }
    free(x);
    c->pcm = pcm;
    c->frames = n;
}
static void wz_init(void)
{
    int k;
    s_wz_ready = 1;
    for (k = 0; k < WZ_N; k++)
        wz_make(&s_wz[k], k);
}
int game_whiz_get(void)
{
    if (s_whiz_lv < 0) {
        const char *e = getenv("RECOMP_WHIZ");
        int v = e && *e ? atoi(e) : 2;
        s_whiz_lv = v < 0 ? 0 : v > 3 ? 3 : v;
    }
    return s_whiz_lv;
}
void game_whiz_set(int lv) { s_whiz_lv = lv < 0 ? 0 : lv > 3 ? 3 : lv; }
/* The user's own files (mods\recomp\sounds\whiz) are measured once: the loudest sample (to even out the loudness between files) and WHERE it
 * is (a recorded whiz has a lead-in, and the loud moment is the bullet passing the head, so the clip is started that much earlier). */
static float s_wz_pk[SFX_MAXCLIPS], s_wz_pt[SFX_MAXCLIPS];
static int   s_wz_an;
static void wz_analyze(void)
{
    SfxPool *p = &s_sp[SP_WHIZ];
    int k, i;
    s_wz_an = 1;
    for (k = 0; k < p->n; k++) {
        float pk = 0.0001f;
        int at = 0;
        for (i = 0; i < p->c[k].frames * 2; i++) {
            float a = fabsf((float)p->c[k].pcm[i]) / 32768.0f;
            if (a > pk) { pk = a; at = i / 2; }
        }
        s_wz_pk[k] = pk;
        s_wz_pt[k] = (float)at / (float)SFX_RATE;
    }
}
/* Chooses the sound of the next whiz (never the same twice in a row) and says how many seconds before the bullet is at its closest point
 * it has to start. Returns the clip number; game_whiz_play(clip, ...) plays it. */
int game_whiz_pick(float *lead)
{
    int n, k;
    if (!s_sfx_loaded)
        sfx_load_all();
    if (!s_wz_ready)
        wz_init();
    if (s_sp[SP_WHIZ].n > 0 && !s_wz_an)
        wz_analyze();
    n = s_sp[SP_WHIZ].n > 0 ? s_sp[SP_WHIZ].n : WZ_N;
    k = (int)((wz_rand() * 0.5f + 0.5f) * (float)n) % n;
    if (n > 1 && k == s_wz_last)
        k = (k + 1 + (int)((wz_rand() * 0.5f + 0.5f) * (float)(n - 1))) % n;
    s_wz_last = k;
    *lead = s_sp[SP_WHIZ].n > 0 ? s_wz_pt[k] : 0.004f;
    return k;
}
/* miss = metres the bullet passed from the head (0.3 .. 2.2), pan = -1 (it went by on the left) .. +1 (right) */
void game_whiz_play(int k, float miss, float pan)
{
    static const float k_lv[4] = { 0.0f, 0.45f, 0.75f, 1.0f };
    int lv = game_whiz_get();
    float close = 1.0f - miss / 2.4f, vol;
    if (lv <= 0)
        return;
    close = close < 0.0f ? 0.0f : close > 1.0f ? 1.0f : close;
    vol = k_lv[lv] * (0.35f + 0.65f * close) * (0.9f + 0.2f * (wz_rand() * 0.5f + 0.5f));
    if (s_sp[SP_WHIZ].n > 0) {
        SfxClip *c;
        if (k < 0 || k >= s_sp[SP_WHIZ].n)
            return;
        c = &s_sp[SP_WHIZ].c[k];
        xa2_sfx_play(c->pcm, c->frames, vol * 0.85f / s_wz_pk[k], pan, 0);       /* every file brought to the same loudness */
        return;
    }
    if (k >= 0 && k < WZ_N && s_wz[k].pcm)
        xa2_sfx_play(s_wz[k].pcm, s_wz[k].frames, vol, pan, 0);
}
