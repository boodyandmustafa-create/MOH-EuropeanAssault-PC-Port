/* SPEECH and "VANISH" (2026-12-23, his report from 1_24). RECOMP_SPEECH=0 / RECOMP_VANISH=0 = as the original game.
 *
 * 1. Lost speech. Everything spoken, and the long sounds, comes from sound\str.ast through "streams". The game makes TWO, and the
 *    level's ambient sound holds one of them all the time, so one was left for all speech: a line that found it busy (an enemy
 *    shouting is enough) was dropped after its subtitle had been shown. In 1_24 that was the whole answer of the HQ to the air strike
 *    call. Now there are five streams; the soldiers' shouts still share the two of the original game, the other three belong to the
 *    level's own lines; and a line that has to wait keeps its subtitle back until its voice can start.
 *    The level's lines are also 3D sounds that end at 75 m; from far away they stay at a low, readable level.
 * 2. "Vanish". The level script can order a squad to disappear, and it does so at once, also in front of the player: the soldier at the
 *    second radio of 1_24 goes 3 s after the player comes within 20 m, while he is still talking. A friend whom the player can see
 *    now stays until the player has left (game_vanish_tick); enemies go as before. Orders of a scene's own message list ("MD_...") are never held: they
 *    swap a soldier for an actor. */
#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---- streams ------------------------------------------------------------------------------------------------------------------ */
#define SP_POOL    0x524304u        /* the stream list: +0x10 end mark, +0x14 first; node +4 next, +0x14 in use; +0x2C how many */
#define SP_STREAM  0x3350D8u        /* class of a voice that plays from str.ast */
#define SP_EXTRA   3
#define SP_BIG     0x19000u         /* the original's buffer of one stream */
#define SP_SMALL   0xB000u
#define SP_LINE_S  10.0f            /* a line that runs longer than this (a loudspeaker loop) no longer holds the next one back */

static int s_sp = -1;
int game_speech_on(void)
{
    if (s_sp < 0) {
        const char *e = getenv("RECOMP_SPEECH");
        s_sp = !(e && e[0] == '0');
    }
    return s_sp;
}
uint32_t game_speech_bytes(void) { return 2u * SP_BIG + (game_speech_on() ? SP_EXTRA * SP_SMALL : 0u); }
uint32_t game_speech_count(void) { return game_speech_on() ? 2u + SP_EXTRA : 2u; }
/* stream i's part of the buffer; n = what the game computed (all / count) */
uint32_t game_speech_chunk(uint32_t i, uint32_t n)
{
    return game_speech_on() ? (i < 2u ? SP_BIG : SP_SMALL) : n;
}
/* stream i could not be made: 1 = go on with the i streams there are (never fewer than the game's own two) */
int game_speech_short(uint32_t i)
{
    if (!game_speech_on() || i < 2u)
        return 0;
    fprintf(stderr, "[SPEECH] only %u streams could be made\n", (unsigned)i);
    return 1;
}

static int sp_ok(uint32_t p) { return (p >= 0x10000u && p < 0x04000000u) || (p >= 0x80000000u && p < 0x84000000u); }
static int sp_used(int *total)
{
    uint32_t pool = MEM32(SP_POOL), n, end;
    int used = 0, all = 0;
    if (sp_ok(pool)) {
        end = pool + 0x10u;
        for (n = MEM32(pool + 0x14u); sp_ok(n) && n != end && all < 32; n = MEM32(n + 4u), all++)
            used += MEM32(n + 0x14u) != 0;
    }
    *total = all;
    return used;
}

static unsigned s_sp_log;
static void sp_say(const char *what, uint32_t v, float waited)
{
    int all, used;
    if (s_sp_log++ >= 400u)
        return;
    used = sp_used(&all);
    fprintf(stderr, "[SPEECH] %s event %08X type %u dist %.1f waited %.1f s, streams %d of %d\n", what, (unsigned)MEM32(v + 0x74u),
            (unsigned)MEM32(v + 0x58u), (double)MEMF(v + 0x4Cu), (double)waited, used, all);
}

/* sub_001AED50, before a voice asks for a stream: 1 = not this one (the game then drops it, as it always did when none was free) */
int game_speech_refuse(uint32_t v)
{
    uint32_t type;
    int used, all, no;
    if (!game_speech_on())
        return 0;
    type = MEM32(v + 0x58u);
    if (type == 2u)
        return 0;
    used = sp_used(&all);
    if (used < 2)
        return 0;
    no = (type >= 3u && type <= 5u) || all - used < 2;      /* shouts: the original's two. Ambient sound: one stays free for a line */
    if (no)
        sp_say("no stream for", v, 0.0f);
    return no;
}

static struct { uint32_t v, ev; float t; DWORD seen; } s_wait[16];      /* lines waiting: how long */
static struct { uint32_t v, ev; DWORD at; } s_said[16];                 /* lines let go: since when */
static int s_said_n;

/* another line of the script is being spoken: a voice of the manager's list that was let go a moment ago and is not finished */
static int sp_talking(uint32_t mgr, uint32_t me, DWORD now)
{
    uint32_t end = mgr + 0x200u, n;
    int guard = 0, i;
    for (n = MEM32(mgr + 0x204u); sp_ok(n) && n != end && guard < 256; n = MEM32(n + 4u), guard++) {
        uint32_t v = MEM32(n + 8u);
        if (v == me || !sp_ok(v) || MEM32(v) != SP_STREAM || MEM32(v + 0x58u) != 2u || MEM8(v + 0x44u))
            continue;
        if (MEM32(v + 0x54u) == MEM32(me + 0x54u))      /* another part of the same line */
            continue;
        for (i = 0; i < 16; i++)
            if (s_said[i].v == v && s_said[i].ev == MEM32(v + 0x74u) && now - s_said[i].at < (DWORD)(SP_LINE_S * 1000.0f))
                return 1;
    }
    return 0;
}

/* sub_001B0F80, a voice whose delay is over, before its subtitle is shown and its sound started: 1 = not yet, ask again in 0.05 s */
int game_speech_hold(uint32_t mgr, uint32_t v, float dt)
{
    DWORD now;
    uint32_t ev;
    int i, k = -1, old = 0, all, used, busy;
    if (!game_speech_on() || MEM32(v) != SP_STREAM || MEM32(v + 0x58u) != 2u || MEM8(v + 0x44u))
        return 0;
    now = GetTickCount();
    ev = MEM32(v + 0x74u);
    for (i = 0; i < 16; i++) {
        if (s_wait[i].v == v && s_wait[i].ev == ev && now - s_wait[i].seen < 60000u) { k = i; break; }
        if (s_wait[i].seen < s_wait[old].seen || !s_wait[i].v) old = i;
    }
    used = sp_used(&all);
    busy = all > 0 && used >= all;
    {
        float t = k >= 0 ? s_wait[k].t : 0.0f;
        if ((t < 5.0f && sp_talking(mgr, v, now)) || (t < 8.0f && busy)) {
            if (k < 0) {
                k = old;
                s_wait[k].v = v;
                s_wait[k].ev = ev;
                s_wait[k].t = 0.0f;
            }
            s_wait[k].t += 0.05f + (dt > 0.0f && dt < 0.5f ? dt : 0.0f);
            s_wait[k].seen = now;
            return 1;
        }
        sp_say(busy ? "NO STREAM for line" : "line", v, t);
    }
    if (k >= 0)
        s_wait[k].v = 0;
    s_said[s_said_n].v = v;
    s_said[s_said_n].ev = ev;
    s_said[s_said_n].at = now;
    s_said_n = (s_said_n + 1) & 15;
    return 0;
}

/* sub_001ADAD0: the level of a voice after its distance (vol; base = +0x1C). The script's lines never fall below a readable level. */
float game_speech_level(uint32_t v, float vol)
{
    float d, k;
    if (MEM32(v) != SP_STREAM || MEM32(v + 0x58u) != 2u || !game_speech_on())
        return vol;
    d = MEMF(v + 0x4Cu);
    if (!(d >= 0.0f))
        return vol;
    k = d <= 60.0f ? 0.45f : d >= 120.0f ? 0.2f : 0.45f - (d - 60.0f) * (0.25f / 60.0f);
    k *= MEMF(v + 0x1Cu);
    return vol < k ? k : vol;
}

/* ---- "Vanish" ------------------------------------------------------------------------------------------------------------------ */
#define VA_N 16
#define VA_SOLDIER 0x317008u
static struct { uint32_t s; DWORD at, seen; } s_va[VA_N];               /* soldier, when ordered, when last in view */
static int s_va_n;
extern int game_coop_split_active(void);

static int va_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_VANISH");
        on = !(e && e[0] == '0');
    }
    return on;
}
static int va_alive(uint32_t s)
{
    float h;
    if (!sp_ok(s) || MEM32(s) != VA_SOLDIER)
        return 0;
    h = MEMF(s + 0x2CFCu);                                              /* health meter: +0x2C60, state +0x88 (3 = dead), now +0x9C */
    return MEM32(s + 0x2CE8u) != 3u && h > 0.0f && h < 100000.0f;
}
/* how far he is from the player; *front = the player is looking his way (60 degrees to each side). < 0: no player */
static float va_dist(uint32_t s, int *front)
{
    uint32_t pl = MEM32(0x3E8D08), cam = MEM32(0x3E8CF8);
    float dx, dy, fx, fy, d, l;
    *front = 0;
    if (!sp_ok(pl) || !sp_ok(cam))
        return -1.0f;
    dx = MEMF(s + 0x60u) - MEMF(pl + 0x90u);
    dy = MEMF(s + 0x64u) - MEMF(pl + 0x94u);
    fx = MEMF(cam + 0x40u);
    fy = MEMF(cam + 0x44u);
    d = sqrtf(dx * dx + dy * dy);
    l = sqrtf(fx * fx + fy * fy);
    if (!(d < 100000.0f))
        return -1.0f;
    *front = d < 0.5f || (l > 0.01f && dx * fx + dy * fy > 0.5f * d * l);
    return d;
}
/* the name of the script object that sent the message (as the game's own error text finds it: sub_00039DA0) */
static int va_sender(uint32_t msg, char *out, int cap)
{
    uint32_t p;
    int i = 0;
    out[0] = 0;
    if (!sp_ok(msg) || MEM32(msg) != 0x3020E0u || !sp_ok(p = MEM32(msg + 0x34u)) || !sp_ok(p = MEM32(p + 4u)) || !sp_ok(p = MEM32(p + 8u)) ||
        !sp_ok(p = MEM32(p)))
        return 0;
    for (; i < cap - 1; i++) {
        uint8_t c = MEM8(p + (uint32_t)i);
        if (c < 0x20u || c > 0x7Eu)
            break;
        out[i] = (char)c;
    }
    out[i] = 0;
    return i;
}

/* sub_00024E50, for each soldier of the squad: 1 = he stays for now */
int game_vanish_hold(uint32_t s, uint32_t msg)
{
    char who[64];
    int front, i, n, hold;
    float d;
    if (!va_on() || !va_alive(s))
        return 0;
    n = va_sender(msg, who, sizeof who);
    d = va_dist(s, &front);
    hold = n > 0 && strncmp(who, "MD_", 3) && !game_coop_split_active() && MEM32(s + 0xD8u) != 3u &&
           d >= 0.0f && (d < 12.0f || (front && d < 45.0f)) && s_va_n < VA_N;
    fprintf(stderr, "[VANISH] soldier %08X (team %u) ordered away by '%s', %.1f m from the player%s: %s\n", (unsigned)s,
            (unsigned)MEM32(s + 0xD8u), who, (double)d,
            front ? " in view" : "", hold ? "he stays until the player has left" : "gone");
    if (!hold)
        return 0;
    for (i = 0; i < s_va_n; i++)
        if (s_va[i].s == s)
            return 1;
    s_va[s_va_n].s = s;
    s_va[s_va_n].at = s_va[s_va_n].seen = GetTickCount();
    s_va_n++;
    return 1;
}
void game_vanish_forget(uint32_t s)                     /* soldier made or destroyed at this address */
{
    int i;
    for (i = 0; i < s_va_n; i++)
        if (s_va[i].s == s) {
            s_va[i] = s_va[--s_va_n];
            return;
        }
}
void game_vanish_drop(void)                             /* sub_0012F0B0: the level ends or starts again, the soldiers go with it */
{
    if (s_va_n)
        fprintf(stderr, "[VANISH] level end / restart: %d orders dropped\n", s_va_n);
    s_va_n = 0;
}

static uint32_t va_call(uint32_t va, uint32_t self, int narg, uint32_t arg)
{
    recomp_func_t f = recomp_lookup(va);
    uint32_t sp = g_esp;
    if (!f)
        return 0;
    g_ecx = self;
    if (narg)
        PUSH32(g_esp, arg);
    PUSH32(g_esp, 0x000FFF00u);
    f();
    g_esp = sp;
    return g_eax;
}
/* what sub_00024E50 does for one soldier */
static void va_do(uint32_t s)
{
    uint32_t r_eax = g_eax, r_ecx = g_ecx, r_edx = g_edx, r_ebx = g_ebx, r_esi = g_esi, r_edi = g_edi, r_ebp = g_ebp, r_esp = g_esp;
    uint32_t p = (r_esp - 0x100u) & ~15u, to;
    g_esp = p - 0x20u;
    to = va_call(MEM32(MEM32(s) + 0x40u), s, 0, 0);
    if (sp_ok(to)) {
        va_call(0x000169F0u, p, 0, 0);
        va_call(0x00016940u, p, 0, 0);
        va_call(MEM32(MEM32(to) + 4u), to, 1, p);
        MEM32(p + 8u) = 0x2FEC40u;
        if (MEM32(p + 0xCu))
            va_call(0x0012F650u, 0, 1, p + 8u);
        MEM32(p + 0xCu) = 0;
        MEM32(p) = 0x2FF1B8u;
        va_call(0x0014B350u, p, 0, 0);
    }
    g_eax = r_eax; g_ecx = r_ecx; g_edx = r_edx; g_ebx = r_ebx; g_esi = r_esi; g_edi = r_edi; g_ebp = r_ebp; g_esp = r_esp;
}
/* sub_0012F0F0, once a world tick, before the game's own postponed deletes: whoever can go without being seen goes */
void game_vanish_tick(void)
{
    DWORD now;
    int i;
    if (!s_va_n)
        return;
    now = GetTickCount();
    for (i = s_va_n - 1; i >= 0; i--) {
        uint32_t s;
        int front, late;
        float d;
        if (i >= s_va_n)                                /* va_do ended more than one of them */
            continue;
        s = s_va[i].s;
        late = now - s_va[i].at > 120000u;
        if (!va_alive(s)) {                             /* killed meanwhile: the game has done the rest */
            s_va[i] = s_va[--s_va_n];
            continue;
        }
        d = va_dist(s, &front);
        if (d < 0.0f)
            continue;
        if (front)
            s_va[i].seen = now;
        if (!(d > 60.0f || (now - s_va[i].seen > 1000u && d > (late ? 10.0f : 30.0f))))
            continue;
        s_va[i] = s_va[--s_va_n];
        fprintf(stderr, "[VANISH] soldier %08X goes now, %.1f m from the player, out of view\n", (unsigned)s, (double)d);
        va_do(s);
    }
}

/* ---- room for the things a kept body leaves ------------------------------------------------------------------------------------- */
/* sub_000EF360 (a pool of game objects is made; sp -> return address, name, size, count): "StaticObjects" (225) was full with about 50
 * bodies kept: helmets, dropped things and parts of the level that came later were not made. Two more for each body to be kept. */
void game_statics_room(uint32_t sp)
{
    extern int game_keep_get(void);
    int k;
    if (MEM32(sp + 4u) != 0x3174A4u || !MEM32(sp + 0xCu) || (k = game_keep_get()) <= 0)
        return;
    k = 2 * (k < 150 ? k : 150);
    fprintf(stderr, "[POOLS] StaticObjects: %u of the level + %d for kept bodies\n", (unsigned)MEM32(sp + 0xCu), k);
    MEM32(sp + 0xCu) = MEM32(sp + 0xCu) + (uint32_t)k;
}
