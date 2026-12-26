/*
 * NV2A pixel work on the host GPU (Direct3D 11). See nv2a_gpu.h.
 */
#include "nv2a_gpu.h"

/* HUD visibility (Recomp Settings "HUD: Whole HUD" = Auto): 1 while the added HUD pieces (stamina bar, armor ring, hit marker, and in
 * screen_fx.c the grenade timer / warnings / fire mode badge) must not be drawn. Written by the game side (game_patches.c cheats_poll). */
volatile int g_recomp_hud_hidden;

#if defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "fx_cache.h"
#include "../d3d/d3d8_swizzle.h"
#include "nv2a_vsh_interp.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);

/* ---- device ---------------------------------------------------------- */

static int s_on = -1;                  /* -1: not decided yet */
/* RECOMP_GPU_SCALE (1-4): every surface is drawn at this many times the
 * guest's resolution; RECOMP_GPU_RES=WxH instead sizes the 640x480 frame
 * to WxH, each axis on its own (2560x1440 for the title's widescreen
 * mode, which draws 16:9 squeezed into 640x480). The guest copy stays at
 * its own size: what goes up (surf_upload) is enlarged and what comes back
 * (surf_readback) is averaged down, and the viewport, scissor, clears and
 * occlusion counts are scaled to match. The shaders work in the guest's
 * pixel units throughout (vsc is 1/the guest size), so nothing else
 * changes. */
static float s_sx = 1.0f, s_sy = 1.0f;
static int s_scaled;
#define SC_W(v) ((UINT)((float)(v) * s_sx + 0.5f))
#define SC_H(v) ((UINT)((float)(v) * s_sy + 0.5f))
#define SC_X(v) ((LONG)((float)(v) * s_sx + 0.5f))
#define SC_Y(v) ((LONG)((float)(v) * s_sy + 0.5f))
static int scale_blit(ID3D11ShaderResourceView *src, ID3D11RenderTargetView *dst,
                      UINT w, UINT h, int linear);
static void scale_init(void);
static ID3D11Device *s_dev;
static ID3D11DeviceContext *s_ctx;
static ID3D11DeviceContext1 *s_ctx1;   /* ClearView, when available */
static ID3D11VertexShader *s_vs;
static ID3D11PixelShader *s_ps;
static ID3D11InputLayout *s_il;
static ID3D11Buffer *s_vb, *s_cb_vs, *s_cb_ps;
static ID3D11RasterizerState *s_rs;
static UINT s_vb_bytes, s_vb_pos;
static ID3D11Buffer *s_ib;              /* indices, a ring like s_vb */
static UINT s_ib_pos;
#define GPU_IB_BYTES (4u << 20)
static uint32_t s_frame = 1;
extern volatile int g_gpu_ao;
extern volatile int g_gpu_cs;                   /* contact shadows 0..3, folded into the AO passes (see ao_run) */
extern volatile int g_gpu_spec;                 /* sun shine on world surfaces 0..3, also folded into the AO passes */
int nv2a_gpu_wet_on(void);                      /* Weapon rain is on and the world is wet (defined with the weapon's state): the AO passes also carry the wet world (darker, glazed, ripples) */
extern volatile int g_gpu_sky_nomoon;
extern volatile int g_gpu_sky;                  /* sky 0..2: clouds, moon and stars drawn over the sky pixels, also folded into the AO passes (see ao_run) */
extern volatile int g_gpu_planes;               /* sky planes 0 Off .. 3 Many (mygame planes.c; drawn by planes_draw over the sky pixels, in the sky pass) */
extern volatile int g_gpu_mb;                   /* motion blur 0..3: the camera's own movement smeared over the world, in the AO passes (see psmb) */
extern volatile int g_gpu_filter;               /* screen filter 0 Off .. 7 (screen_filter.c): one pass over the finished world and gun, before the HUD (filter_run) */
extern volatile int g_gpu_filter_str;           /* its strength 0 Low, 1 Medium, 2 High */
extern void sf_gpu_consts(int mode, int str, float *o);
static void filter_run(void);
extern float lens_water_bend_scale(void);
extern float lens_water_circle(void);
extern float lens_water_look(int i);             /* lens_water.c: the highlight / dark rim / shadow multipliers of the drops' drawing (F1 Effects) */
extern const uint8_t *lens_water_blood_plane(void);
extern int lens_water_active(void);              /* lens_water.c: rain / blood drops are on the glass: one pass bends the finished picture through them (lens_run) */
extern void lens_water_set_view(int w, int h);
extern const uint8_t *lens_water_acquire(int *w, int *h, uint32_t *seq);
extern void lens_water_release(void);
extern int wpn_water_active(void);               /* weapon_water.c: the second copy of the simulation, on the first-person gun (Weapon rain style: Water lens) */
extern void wpn_water_set_view(int w, int h);
extern const uint8_t *wpn_water_acquire(int *w, int *h, uint32_t *seq);
extern void wpn_water_release(void);
extern float wpn_water_bend_scale(void);
extern float wpn_water_look(int i);
extern void wpn_water_rain(float strength, int level);
extern void wpn_water_clear(void);
extern void wpn_water_set_pause_cb(int (*cb)(void));
static void lens_run(int at_end);
extern int game_blood_flow_get(void);          /* mygame blood_stain.c: the running blood (blood_flow.c) is on */
extern int game_blood_fx_get(void);
extern int gib_any(void);                       /* mygame gibs.c: pieces of blown-apart soldiers are in the world */             /* mygame blood_stain.c: the running blood or the blood pools (blood_pool.c) are on: the world-end marker, the depth copies and flow_late are needed */
extern int blood_pool_any(void);
static uint32_t s_fl_done;                      /* the frame flow_late last drew in */
static uint32_t s_pl_done;                      /* the frame pool_early last drew the pools in (flow_late then leaves them out) */
static int s_pd_cap_ok;                         /* pd_capture copied this frame's world depth just now */
static uint32_t s_fl_dg[2];                     /* [FLOWPASS] diagnostics: after the depth clear, before the end marker: depth-tested, no depth write, > 8 vertices, not EQUAL; after the marker: draws with a vertex program */
static void winter_print_late(void);
static void flow_late(void);                    /* in-frame blood flow: at the weapon pass's end marker, before the HUD (nv2a_gpu_pd_late) */
extern int blood_flow_any(void);
extern volatile int g_gpu_xl;                   /* explosion light 0..3: a short warm light round every explosion, an additive pass of the AO passes (see psxl) */
int nv2a_gpu_xl_active(void);                   /* the setting is on and a light is alive: only then the passes run for it */
extern volatile int g_planes_strike;               /* mygame planes.c: an air strike plane is in the sky */
#define PL_ON (g_gpu_planes > 0 || g_planes_strike)
extern int game_crate_active(void);                /* the weapon crate is drawn inside the scene: its target and depth are tracked too */
#define AO_ON (game_crate_active() || g_gpu_ao > 0 || g_gpu_cs > 0 || g_gpu_spec > 0 || g_gpu_sky > 0 || PL_ON || g_gpu_mb > 0 || g_gpu_filter > 0 || lens_water_active() || nv2a_gpu_wet_on() || game_blood_fx_get() || gib_any() || nv2a_gpu_xl_active())
static void ao_log(void);
static int s_sky_offm;                       /* RECOMP_SKY_OFF: debug bits 1 stars, 2 moon, 4 clouds, 8 tint, 16 output nothing, 32 no sky draw at all */
static uint32_t s_sky_done, s_sky_tried;    /* the frame the sky pass last ran / was last tried early */
static uint32_t s_world_over;               /* weapon crate only: the frame whose world depth is gone, so it is not drawn into the scene any more */
static uint32_t s_sky_trig, s_aod_after;     /* [SKYFRAMES]: world draws before the sky pass in this frame / big-target draws after it */
static uint32_t s_aod[6], s_aod_w, s_aod_h;   /* [AODIAG] draws: all, big landscape target, with depth, depth write on, not weapon pass, not weapon/HUD draw; the widest target seen */
static uint32_t s_ao_draws, s_ao_done, s_ao_frames, s_ao_ran;   /* ambient occlusion (its block, before draw_common): world draws this frame, the frame it last ran, counters */

/* RECOMP_GPU_STATS: every 60 frames, where the executor's GPU time went. */
static struct {
    uint32_t draws, readbacks, uploads, textures, rtt, rtt_copies;
    uint32_t up_new, up_stale, up_hash;
    double map_ms, gpu_ms;
    uint32_t gpu_frames;
    double readback_ms, upload_ms;
} s_st;
static double now_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

#define GPU_VB_BYTES (8u << 20)

/* ---- WEAPON LIGHTING (nv2a_gpu.h) ---------------------------------------------------------------------------------------------
 * The first-person weapon's opaque draws run their normal combiner shader and then wpn_post() below, which adds
 *   - a view-space normal from the screen derivatives of the position rebuilt from SV_Position (clip w) and a bump
 *     from the screen derivatives of a height made of the picture's own luminance (the game has no normal maps), plus the
 *     height of the rain drops;
 *   - tracked area lights, a world-aligned reflection cube (t10) and optional material masks (t6) for Specular surfaces;
 *   - environment light: a 256x144 mip copy of the scene (t4): a colour cast from its average, and a reflection
 *     looked up by the reflected view ray as a screen position (rays pointing behind the camera fall back to the average);
 *   - dust, blood and rain drops, made in the shader (value noise and a drop grid in the texture's own coordinates), their
 *     amounts coming from the game side (explosions / hits near the player, rain) in the WPN constants (b5).
 * Cached shader variants carry WPN_VERSION in their key: bump it whenever k_wpn_hlsl changes. */
#define WPN_VERSION 88u                 /* 88 (2026-12-23): the blood's noise only where its blob can be, a spot's place only when there is a spot; 87: what adds nothing is skipped (no dust, a blood event not in use, a light behind the surface); the same picture */
#define MOSIN_V4 0x4D4E565056340001ULL
volatile int g_mosin_tone=55, g_mosin_shine=100, g_mosin_width=50, g_mosin_height=100, g_mosin_ao=100;
static void weapon_steel_finish(const Nv2aGpuProgram *pg, float ws0[4], float ws1[4], float *width)
{
    *width=0;
    ws0[3]=1.0f;
    if (!pg || !pg->weapon || pg->hand || pg->nused!=5) return;
    int tone,shine,spread;
    if (pg->plx_hash==MOSIN_V4) {
        tone=g_mosin_tone; shine=g_mosin_shine; spread=g_mosin_width;
    } else if (pg->plx_hash>=0x5354454E48440001ULL && pg->plx_hash<=0x5354454E48440003ULL) {
        tone=33; shine=99; spread=30;
    } else if (pg->plx_hash==0x4D50323848440001ULL || pg->plx_hash==0x4D50323848440002ULL) {
        tone=15; shine=77; spread=30;
    } else return;
    ws0[3]=tone*0.01f;
    *width=1.0f+spread*0.01f;
    ws1[1]*=shine*0.01f;
}
static const char k_wpn_hlsl[] =
"cbuffer WPN : register(b5) {\n"
"  float4 wp0;     /* x strength, y tan(half fov) across, z tan(half fov) down, w seconds */\n"
"  float4 wp1;     /* x dust, y unused, z wet (rain), w environment copy valid */\n"
"  float4 wp2;     /* rgb blood colour, w pattern seed */\n"
"  float4 wp3;     /* xy render target size, z world camera */\n"
"  float4 bl[8];   /* blood events: x, y centre, z size, w age in seconds (negative: unused) */\n"
"  float4 bs[8];   /* blood events: x seed, y strength */\n"
"  float4 wl0;     /* xyz direction to the light (view space, x right, y up, z forward), w how directional it is, 0..1 */\n"
"  float4 wl1;     /* rgb colour of the light */\n"
"  float4 wp4;     /* x 1 on the gun, 0 on the hands / arms: the hands get no weapon light or reflection */\n"
"  float4 ws0;     /* rough map, metal map, environment probe, steel tone (0 disables specular) */\n"
"  float4 ws1;     /* roughness bias, strength, debug, active count */\n"
"  float4 ws2[15]; /* view-space position in metres, radiance */\n"
"  float4 ws3[15]; /* linear colour, angular radius */\n"
"  float4 wp5;     /* the drops' look (F1 Effects): x highlight, y dark rim, z bending, all multipliers (1 = as shipped) */\n"
"  float4 wrR[3];  /* view to world rotation */\n"
"  float4 sunDir, sunRGB, mosin;\n"
"};\n"
"Texture2D wrMaterial : register(t6);\n"
"TextureCube wrCube : register(t10);\n"
"Texture2D txe : register(t4);\n"
"SamplerState sme : register(s4);\n"
"Texture2D wtx : register(t9);                /* the gun's water: one wrapping square tile of the drop simulation (weapon_water.c), R G slope, B thickness, A coverage; wp4.w 1 = valid */\n"
"SamplerState wsm : register(s9);\n"
"float wh21(float2 p) { float3 q = frac(float3(p.x, p.y, p.x) * 0.1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }\n"
"float wvn(float2 p) { float2 i = floor(p), f = frac(p); f = f * f * (3.0 - 2.0 * f);\n"
"  return lerp(lerp(wh21(i), wh21(i + float2(1, 0)), f.x), lerp(wh21(i + float2(0, 1)), wh21(i + float2(1, 1)), f.x), f.y); }\n"
"float wfbm(float2 p) { return 0.5 * wvn(p) + 0.25 * wvn(p * 2.03 + 7.1) + 0.125 * wvn(p * 4.11 + 3.7); }\n"
"float wseg(float2 p, float2 a, float2 b) { float2 pa = p - a, ba = b - a; float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6)); return length(pa - ba * h); }\n"
"/* water on the weapon: coverage, dark rim, and the surface tilt of the drops (view space x right, y up) */\n"
"struct WAcc { float cov; float ring; float2 tilt; };\n"
"void wdrop(float2 p, float2 c, float r, inout WAcc a) {\n"
"  float2 d = p - c; float k = length(d) / max(r, 1e-5);\n"
"  if (k < 1.0) {\n"
"    float m = smoothstep(1.0, 0.8, k);\n"
"    a.cov = max(a.cov, m); a.ring = max(a.ring, m * smoothstep(0.45, 1.0, k)); a.tilt += d / max(r, 1e-5) * 1.1 * m;\n"
"  }\n"
"}\n"
"/* a running drop: round head, the water it drags behind it (up the surface, +y) tapers into a tail, like a real teardrop */\n"
"void wteardrop(float2 p, float2 c, float r, inout WAcc a) {\n"
"  float2 d = p - c; float dq = d.y > 0.0 ? d.y * 0.5 : d.y;\n"
"  float k = length(float2(d.x * (d.y > 0.0 ? 1.0 + 0.8 * saturate(d.y / (r * 2.0)) : 1.0), dq)) / max(r, 1e-5);\n"
"  if (k < 1.0) {\n"
"    float m = smoothstep(1.0, 0.8, k);\n"
"    a.cov = max(a.cov, m); a.ring = max(a.ring, m * smoothstep(0.45, 1.0, k)); a.tilt += float2(d.x, dq) / max(r, 1e-5) * 1.1 * m;\n"
"  }\n"
"}\n"
"/* beads: one per 16 mm cell, each with its own cycle (they swell, hold, creep down a little, shrink); wetter = more cells have one */\n"
"void wbeads(float2 p, float t, float wet, inout WAcc a) {\n"
"  float cs = 0.016; float2 id = floor(p / cs);\n"
"  [unroll] for (int j = -1; j <= 1; j++) {\n"
"    [unroll] for (int i = -1; i <= 1; i++) {\n"
"      float2 cell = id + float2(i, j);\n"
"      float3 n = float3(wh21(cell), wh21(cell + 7.7), wh21(cell + 19.3));\n"
"      if (n.x > wet * 0.8) continue;\n"
"      float ph = frac(t / (18.0 + 22.0 * n.y) + n.z);\n"
"      float life = smoothstep(0.0, 0.15, ph) * (1.0 - smoothstep(0.8, 1.0, ph));\n"
"      float rad = (0.0013 + 0.0022 * n.y * n.y) * life;\n"
"      float2 c = (cell + 0.5 + (float2(wh21(cell + 3.1), wh21(cell + 11.9)) - 0.5) * 0.6) * cs;\n"
"      c.y -= smoothstep(0.55, 0.8, ph) * n.y * 0.5 * cs * step(0.5, n.z);\n"
"      wdrop(p, c, rad, a);\n"
"    }\n"
"  }\n"
"}\n"
"/* runners: in 20 mm columns, three slots each: a drop that swells, then slides down in jerks (stick and slip), leaving a thin wet trail */\n"
"void wrunners(float2 p, float t, float wet, inout WAcc a) {\n"
"  float cw = 0.020; float cx = floor(p.x / cw);\n"
"  [unroll] for (int i = -1; i <= 1; i++) {\n"
"    float col = cx + i;\n"
"    [unroll] for (int j = 0; j < 3; j++) {\n"
"      float jj = j * 3.7;\n"
"      float4 n = float4(wh21(float2(col, jj)), wh21(float2(col + 5.1, jj + 1.3)), wh21(float2(col + 9.7, jj + 2.9)), wh21(float2(col + 13.3, jj + 4.1)));\n"
"      if (n.x > wet * 0.55) continue;\n"
"      float u = frac(t / (7.0 + 9.0 * n.y) + n.z);\n"
"      float y0 = 0.05 - 0.35 * n.w;\n"
"      float L = 0.06 + 0.14 * n.y;\n"
"      float sp = u * 4.0;\n"
"      float s = L * (floor(sp) + smoothstep(0.55, 1.0, frac(sp))) * 0.25;\n"
"      float yc = y0 - s;\n"
"      float xc = (col + 0.5 + (n.w - 0.5) * 0.5 + 0.17 * sin(s * 55.0 + n.z * 6.28) + 0.11 * sin(s * 131.0 + n.x * 9.0)) * cw;   /* a wandering path, never a straight line */\n"
"      float fade = 1.0 - smoothstep(0.9, 1.0, u);\n"
"      float r = (0.0026 + 0.0014 * n.z) * smoothstep(0.0, 0.08, u) * fade;\n"
"      r *= 1.0 + 0.9 * smoothstep(0.1, 0.9, u);   /* it gathers the beads on its way: the longer it runs, the fatter it is */\n"
"      wteardrop(p, float2(xc, yc), r, a);\n"
"      if (p.y > yc && p.y < y0 && s > 0.004) {\n"
"        float along = (p.y - yc) / s;\n"
"        float w = 0.0009 * (1.0 - 0.6 * along);\n"
"        float m = smoothstep(w, w * 0.3, abs(p.x - xc)) * (1.0 - along * 0.7) * 0.55 * fade;\n"
"        a.cov = max(a.cov, m * 0.5);\n"
"        a.tilt.x += (p.x - xc) / max(w, 1e-5) * 0.35 * m;\n"
"      }\n"
"    }\n"
"  }\n"
"}\n"
"#ifndef WPN_LEAN\n"
"/* one blood event (a hit): an irregular blob and a spray of spots round it, thinning outward; the bigger spots creep down as it ages\n"
"   and the whole thing goes from bright red and wet to dark and dull, then fades. bw / bf: weights for the average freshness */\n"
"void wblood(float2 p, float2 c, float4 e, float2 sd, float2 gdir, inout float bcov, inout float bw, inout float bf, inout float2 bt) {\n"
"  if (e.w < 0.0) return;\n"
"  float2 r = (p - c) / max(e.z, 1e-4);\n"
"  float rr = length(r);\n"
"  if (rr > 1.3) return;\n"
"  float age = e.w;\n"
"  float fresh = 1.0 - smoothstep(4.0, 70.0, age);\n"
"  float life = 1.0 - smoothstep(110.0, 190.0, age);\n"
"  float R = 0.08 + 0.10 * sd.y;\n"
"  float cov = 0.0;\n"
"  [branch] if (rr * 0.75 < R) cov = smoothstep(R, R * 0.8, rr * (0.75 + wfbm(r * 3.5 + sd.x * 13.0) * 0.7));   /* outside that the blob is never there: no noise needed */\n"
"  float2 tl = 0;\n"
"  float2 g = r * 7.0 + sd.x * 37.0;\n"
"  float2 id = floor(g);\n"
"  float2 smear = gdir * min(age * 0.02, 1.6);\n"
"  float2 lo = -0.22 + min(smear, 0.0), hi = 1.22 + max(smear, 0.0);      /* where a cell's spot can be at all, from the cell's corner: its place is 0.2 .. 0.8 inside, it is at most 0.418 wide, and it creeps down */\n"
"  [unroll] for (int j = -1; j <= 1; j++) {\n"
"    [unroll] for (int i = -1; i <= 1; i++) {\n"
"      float2 cell = id + float2(i, j);\n"
"      float2 in1 = g - cell;\n"
"      [branch] if (any(in1 < lo) || any(in1 > hi)) continue;\n"
"      float hx = wh21(cell);\n"
"      float rc = length((cell + 0.5 - sd.x * 37.0) / 7.0);\n"
"      float near1 = saturate(1.0 - rc / 1.15);\n"
"      [branch] if (hx <= near1 * sqrt(near1) * (0.2 + 0.4 * sd.y)) {          /* most cells have no spot: their other two numbers are never needed */\n"
"        float hy = wh21(cell + 4.3), hz = wh21(cell + 8.9);\n"
"        float rad = (0.10 + 0.28 * hz) * (1.1 - 0.6 * saturate(rc / 1.15));\n"
"        float2 c0 = cell + 0.2 + 0.6 * float2(hy, hz);\n"
"        float slide = rad > 0.2 && hy > 0.35 ? min(age * 0.02 * hy, 1.6) : 0.0;\n"
"        float2 c1 = c0 + gdir * slide;\n"
"        float dd = wseg(g, c0, c1) / rad;\n"
"        float m = smoothstep(1.0, 0.65, dd);\n"
"        cov = max(cov, m);\n"
"        tl += (g - c1) / rad * 0.9 * m;\n"
"      }\n"
"    }\n"
"  }\n"
"  cov *= life * saturate(sd.y * 1.5 + 0.2);\n"
"  bcov = max(bcov, cov);\n"
"  bw += cov;\n"
"  bf += fresh * cov;\n"
"  bt += tl * fresh * life;\n"
"}\n"
"float4 wpn_post(float4 col, float4 sp, float2 uv, float3 base) {\n"
"  float str = wp0.x, dust = wp1.x, wet = wp1.z, seed = wp2.w;\n"
"  float depth = max(sp.w,1e-6);\n"
"  float3 P = float3((sp.x / wp3.x * 2.0 - 1.0) * wp0.y, (1.0 - sp.y / wp3.y * 2.0) * wp0.z, 1.0) * (wp3.z > 0.5 ? rcp(depth) : depth);\n"
"  float3 dx = ddx(P), dy = ddy(P);\n"
"  float3 N = cross(dx, dy);\n"
"  float nl = length(N);\n"
"  N = nl > 1e-12 ? N / nl : float3(0, 0, -1);\n"
"  if (dot(N, P) > 0.0) N = -N;\n"
"  float lum = dot(col.rgb, float3(0.299, 0.587, 0.114));\n"
"  float mxc = max(col.r, max(col.g, col.b)), mnc = min(col.r, min(col.g, col.b));\n"
"  float sat = (mxc - mnc) / (mxc + 0.02);\n"
"  /* the patterns live on the SURFACE: in the texture's own coordinates, so they move with the gun and the hands whatever they do.\n"
"     Gravity is found from the screen: going down the screen changes uv by ddy(uv). */\n"
"  float2 gx = ddx(uv), gd = ddy(uv);\n"
"  float gl = length(gd);\n"
"  float2 gdir = gl > 1e-9 ? gd / gl : float2(0, 1);\n"
"  bool alongU = abs(gd.x) > abs(gd.y);\n"
"  float gsg = (alongU ? gd.x : gd.y) >= 0.0 ? 1.0 : -1.0;\n"
"  float2 pb = uv * 0.4;\n"
"  float2 pr = (alongU ? float2(uv.y, -gsg * uv.x) : float2(uv.x, -gsg * uv.y)) * 0.4;\n"
"  WAcc a; a.cov = 0; a.ring = 0; a.tilt = float2(0, 0);\n"
"  WAcc ar; ar.cov = 0; ar.ring = 0; ar.tilt = float2(0, 0);\n"
"  float2 ta = float2(0, 0);                                  /* the simulated drops' tilt, in the pattern's axes (x right, y up) */\n"
"  if (wet > 0.01 && wp4.x > 0.5) {                           /* only the gun: hands are skin and cloth, they just get wet (below) */\n"
"    if (wp4.w > 0.5) {                                       /* the drops come from the lens simulation, run on a wrapping tile of the gun's own surface: they cannot follow the camera */\n"
"      float4 m = wtx.SampleLevel(wsm, float2(pr.x, -pr.y) * (1.0 / 0.30), 0);\n"
"      float ca = saturate((m.a - 0.25) * 14.0) * smoothstep(0.0, 0.25, wet);\n"
"      float2 o = (m.rg - 0.5) * 2.0;\n"
"      a.cov = ca; a.ring = ca * smoothstep(0.35, 1.0, length(o));\n"
"      ta = float2(o.x, -o.y) * 1.1 * (0.55 + 0.45 * saturate(m.b * 1.6)) * ca;\n"
"    } else { wbeads(pb, wp0.w, wet, a); wrunners(pr, wp0.w, wet, ar); }   /* no simulation yet: the old painted beads and runners */\n"
"  }\n"
"  float2 tr = alongU ? float2(-gsg * ar.tilt.y, ar.tilt.x) : float2(ar.tilt.x, -gsg * ar.tilt.y);   /* the runners' tilt back in uv axes */\n"
"  a.cov = max(a.cov, ar.cov); a.ring = max(a.ring, ar.ring); a.tilt += tr;\n"
"  a.tilt += alongU ? float2(-gsg * ta.y, ta.x) : float2(ta.x, -gsg * ta.y);\n"
"  float bcov = 0, bw = 0, bf = 0; float2 bt = float2(0, 0);\n"
"  [loop] for (int k = 0; k < 8; k++) {\n"
"    if (bl[k].w < 0.0) continue;\n"
"    float2 c2 = frac(bl[k].xy * float2(1.7, 2.3) + bs[k].x * 0.31 + 0.2) * 0.7 + 0.15;   /* a second place on the surface, for the parts that are hidden */\n"
"    /* Some atlases use negative or repeated coordinates. Keep droplets glued to the UV island. */\n"
"    float2 buv = wp4.x > 0.5 ? frac(uv) : uv;\n"
"    wblood(buv, bl[k].xy, bl[k], bs[k].xy, gdir, bcov, bw, bf, bt);\n"
"    float2 secondary = wp4.x > 0.5 ? frac(uv*2.0+bs[k].x*0.37) : uv;\n"
"    float4 event2 = bl[k];\n"
"    if (wp4.x > 0.5) event2.z *= 1.45;\n"
"    wblood(secondary, c2, event2, bs[k].xy * float2(1.0, 0.8), gdir, bcov, bw, bf, bt);\n"
"  }\n"
"  float bfresh = bw > 0.0 ? bf / bw : 0.0;\n"
"  float cw = saturate(a.cov);\n"
"  float2 tuv = a.tilt + bt * 0.8;                           /* the tilt of drops and blood, in uv axes -> view x right, y up through the screen's own derivatives */\n"
"  float jdet = gx.x * gd.y - gx.y * gd.x;\n"
"  float jinv = abs(jdet) > 1e-14 ? 1.0 / jdet : 0.0;\n"
"  float2 tpx = float2(gd.y * tuv.x - gd.x * tuv.y, -gx.y * tuv.x + gx.x * tuv.y) * jinv;\n"
"  float2 tvw = float2(tpx.x, -tpx.y);\n"
"  float tvl = length(tvw);\n"
"  tvw = tvl > 1e-9 ? tvw / tvl * length(tuv) : float2(0, 0);\n"
"  float dmask = 0;\n"
"  [branch] if (dust > 0.0) dmask = saturate(saturate((wfbm(uv * 7.0 + seed) - 0.42) * 3.5) * dust);\n"
"  /* bump from the picture's own brightness (no tangents needed) */\n"
"  float3 facetN = N;\n"
"  float H = lum * 0.8;\n"
"  float3 r1 = cross(dy, N), r2 = cross(N, dx);\n"
"  float det = dot(dx, r1);\n"
"  float3 sg = sign(det) * (ddx(H) * r1 + ddy(H) * r2);\n"
"  float plen = length(dx) + length(dy) + 1e-9;\n"
"  if (abs(det) > 1e-20) N = normalize(abs(det) * N - (2.0 * plen) * sg);\n"
"  float3 Nreal = N;                                         /* the surface's own normal (with the texture's bump), before the leaning below */\n"
"  /* the triangle normal shows as hard facets on the low-poly hands, so it is only a small part of any normal used here. Ns (water film,\n"
"     drops) leans almost fully to the view. Nd (the light) is a pseudo normal from where the pixel is on the weapon: an ellipse round\n"
"     the gun and hands in view angles, so the right part faces right, the top part up (smooth, no facets), plus a little real normal. */\n"
"  float3 Vv = normalize(-P);\n"
"  float3 Ns = normalize(lerp(N, Vv, 0.9));\n"
"  /* where the gun and hands are on a 16:9 view without aiming (measured on screenshots): centre (0.2, -0.6), half size (0.3, 0.45) in view\n"
"     units scaled to that picture; aiming (wp1.y) moves them to the middle. */\n"
"  float2 vxy = float2((sp.x / wp3.x * 2.0 - 1.0) * wp0.y / 0.93, (1.0 - sp.y / wp3.y * 2.0) * wp0.z / 0.525);\n"
"  float2 gcen = lerp(float2(0.2, -0.6), float2(0.02, -0.62), wp1.y), gext = lerp(float2(0.3, 0.45), float2(0.14, 0.38), wp1.y);\n"
"  float3 Np = normalize(float3((vxy - gcen) / gext, -1.0));\n"
"  float3 Nr = normalize(lerp(N, Vv, 0.5));\n"
"  float3 Nd = normalize(Np + 0.08 * Nr);\n"
"  N = normalize(Ns + float3(tvw * 0.9, 0.0));\n"
"  float3 V = Vv;\n"
"  float3 R = reflect(-V, N);\n"
"  float ndv = saturate(dot(N, V));\n"
"  float fres = 0.04 + 0.96 * pow(1.0 - ndv, 5.0);\n"
"  float3 envA = wp1.w > 0.5 ? txe.SampleLevel(sme, float2(0.5, 0.5), 7.0).rgb : float3(0.4, 0.4, 0.4);\n"
"  float2 su = float2(R.x / max(R.z, 0.25) / wp0.y, -R.y / max(R.z, 0.25) / wp0.z) * 0.5 + 0.5;\n"
"  float3 envS = wp1.w > 0.5 ? txe.SampleLevel(sme, saturate(su), 2.5).rgb : envA;\n"
"  float3 env = lerp(envA, envS, smoothstep(0.05, 0.5, R.z));\n"
"  float el = dot(envA, float3(0.299, 0.587, 0.114)) + 0.03;\n"
"  float metal = saturate(1.3 - sat * 2.2);\n"
"  /* the light: where the picture is brightest (found on the CPU). The side of the gun / hand that faces it is brighter, the other side\n"
"     darker, metal gets a highlight and the edges facing the light a rim. Nothing is added to a surface that is not wet or bloody\n"
"     unless a light faces it. */\n"
"  float hg = wp4.x;\n"
"  float lint = wl0.w * str * hg;\n"
"  float3 Lw = wl0.xyz, lcol = wl1.rgb;\n"
"  float ndl = dot(Nd, Lw);\n"
"  float wrapl = saturate(ndl * 0.6 + 0.4);\n"
"  float3 Hh = normalize(Lw + V);\n"
"  /* a broad highlight from the pseudo normal (fixed on the screen, so wide), a tight one on metal only from the real normal (that follows\n"
"     the gun's own shape and movement; the facets were on the skin) */\n"
"  float lspec = pow(saturate(dot(Nd, Hh)), 6.0) * (0.06 + 0.2 * metal) + pow(saturate(dot(Nr, Hh)), 40.0) * smoothstep(0.6, 0.92, metal) * 0.9;   /* only real metal (gun-grey, not skin) */\n"
"  float rim = pow(1.0 - saturate(dot(Nd, V)), 1.5) * saturate(ndl + 0.25);\n"
"  float facing = saturate(ndl * 0.7 + 0.3);                /* how much this part of the weapon faces the light: water and blood shine there */\n"
"  float gloss = saturate(0.2 * wet * facing + 0.8 * cw * (0.4 + 0.6 * facing) + 0.9 * bcov * bfresh * (0.5 + 0.5 * facing)) * (1.0 - 0.75 * dmask);\n"
"  float specAmt = str * hg * (0.15 + 0.85 * fres) * gloss * 1.9;\n"
"  float3 rgb = col.rgb * (1.0 + 0.3 * lint * (2.0 * wrapl - 1.0));\n"
"  rgb *= lerp(float3(1, 1, 1), envA / el, 0.08 * str * hg);\n"
"  /* the highlight is tinted by the surface (not a white add-on) and kept low: it was too bright and white */\n"
"  rgb += lerp(lcol, lcol * saturate(col.rgb * 2.0), 0.6) * (lspec * 0.45 + rim * 0.22) * lint * (0.5 + 0.5 * saturate(el * 3.0));\n"
"  rgb *= 1.0 - lerp(0.30, 0.16, hg) * wet;                 /* wet skin and cloth go darker than wet metal (a porous surface soaks it in) */\n"
"  rgb *= 1.0 - 0.30 * a.ring;\n"
"  rgb = lerp(rgb, float3(0.62, 0.54, 0.42) * (0.25 + el * 0.9), dmask * (0.5 + 0.25 * saturate(dust - 1.0)));\n"
"  float3 bcol = lerp(wp2.rgb * 0.28 + float3(0.012, 0.006, 0.004), wp2.rgb * 1.1, bfresh) * (0.5 + el);\n"
"  /* Retain the selected stain hue against very dark surfaces. */\n"
"  bcol *= 1.0 + hg*bfresh*.55*(1.0-smoothstep(.05,.24,lum));\n"
"  bool hdFinish = wp3.w > 0.5 && ws0.w > 0.0 && hg > 0.5;\n"
"  if (!hdFinish) rgb = lerp(rgb, bcol, bcov * 0.93);\n"
"  rgb += env * specAmt;\n"
"  rgb += env * cw * hg * (0.3 + 1.5 * fres) * (0.4 + 0.6 * facing);\n"
"  rgb += env * (wet * (1.0 - hg)) * (0.05 + 0.9 * fres) * (0.3 + 0.7 * facing) * 0.5;   /* a wet hand only gets a faint sheen */\n"
"  rgb += env * bcov * bfresh * hg * (0.055 + 0.48 * fres) * (0.5 + 0.5 * facing);\n"
"  /* Local sphere lights on a GGX surface. Evaluate in linear light, then add\n"
"     the difference back to the original LDR combiner output. */\n"
"  if (ws0.w > 0.0 && hg > 0.5) {\n"
"    /* Filter the guessed material only. Leave the original diffuse picture sharp. */\n"
"    float2 du = .85*gx, dv = .85*gd;\n"
"    float3 finishRGB = base*.2 + .2*(tx0.SampleGrad(sm0,uv+du,gx*2,gd*2).rgb\n"
"      +tx0.SampleGrad(sm0,uv-du,gx*2,gd*2).rgb+tx0.SampleGrad(sm0,uv+dv,gx*2,gd*2).rgb\n"
"      +tx0.SampleGrad(sm0,uv-dv,gx*2,gd*2).rgb);\n"
"    float hi = max(finishRGB.r, max(finishRGB.g, finishRGB.b)), lo = min(finishRGB.r, min(finishRGB.g, finishRGB.b));\n"
"    float steel = 1.0 - smoothstep(0.30, 0.54, (hi-lo)/(hi+0.035));\n"
"    float rough = 0.73 - 0.40*steel + 0.09*(0.45-hi);\n"
"    float2 relief = 0;\n"
"    float occlusion = 1;\n"
"    if (ws0.x + ws0.y > 0.5) {\n"
"      float4 mat = wrMaterial.SampleGrad(sm0, uv, gx, gd);\n"
"      if (mosin.z>0.5) {\n"
"        float hx = wrMaterial.SampleGrad(sm0,uv+gx,gx,gd).b;\n"
"        float hy = wrMaterial.SampleGrad(sm0,uv+gd,gx,gd).b;\n"
"        relief = clamp(float2(mat.b-hx,hy-mat.b),-.22,.22)*mosin.x;\n"
"        occlusion = max(.18,1.0-(1.0-mat.a)*.62*mosin.y);\n"
"        rgb *= occlusion*clamp(1.0+dot(relief,float2(.62,.90)),.66,1.34);\n"
"      }\n"
"      rough = lerp(rough, 1.0-mat.r, ws0.x);\n"
"      steel = lerp(steel, mat.g, ws0.y);\n"
"    }\n"
"    float film = saturate(0.58*wet + 0.7*cw);\n"
"    rough = lerp(rough, 0.91, dmask);\n"
"    float liquid = bcov*bfresh*bfresh;\n"
"    rough = lerp(rough, lerp(0.78,0.25,bfresh), bcov);\n"
"    float widthHD = saturate(wp3.w-1.0);\n"
"    float hdMask = hdFinish ? saturate(steel*(1.0-dmask)) : 0;\n"
"    if (wp3.w>0.5) {\n"
"      float polish = 1.0-widthHD;\n"
"      float blur = exp2(0.6+2.5*polish);\n"
"      float3 filtered = tx0.SampleGrad(sm0,uv,gx*blur,gd*blur).rgb;\n"
"      float3 ratio = clamp((filtered+0.025)/(base+0.025),0.40,2.5);\n"
"      rgb *= lerp(1.0,ratio,hdMask*(0.24+0.72*polish));\n"
"      rough = lerp(rough,0.15+0.70*widthHD,0.92*hdMask);\n"
"    }\n"
"    rough = clamp(lerp(rough, 0.23, film) + ws1.x, lerp(0.22,0.15,hdMask), 0.98);\n"
"    steel *= (1.0-dmask)*(1.0-bcov);\n"
"    /* Preserve dark finishes. The original combiner already supplies diffuse. */\n"
"    float3 f0 = lerp(float3(0.04,0.04,0.04), 0.115 + 0.48*finishRGB*finishRGB, steel);\n"
"    f0 = lerp(f0,0.025,liquid); /* liquid surface over the dark red layer */\n"
"    float3 ng = normalize(lerp(facetN,Nreal,0.035) + float3(tvw*(0.24+0.16*liquid),0));\n"
"    if (mosin.z>0.5) ng = normalize(ng + float3(relief,0)*.72);\n"
"    float nv = max(0.001, saturate(dot(ng,Vv)));\n"
"    float3 ray = reflect(-Vv, ng);\n"
"    float alpha = rough*rough;\n"
"    float alpha2 = alpha*alpha;\n"
"    float smithV = sqrt(alpha2+(1.0-alpha2)*nv*nv);\n"
"    /* Brushed metal on upward-facing facets. Extend the highlight along\n"
"       the view depth axis, keeping its transverse response narrow. */\n"
"    float3 across = float3(facetN.y,-facetN.x,0);\n"
"    across *= rsqrt(max(dot(across,across),1e-5));\n"
"    float grazing = 1.0-smoothstep(0.18,0.52,saturate(dot(facetN,Vv)));\n"
"    /* Keep warm dark finishes eligible for the moving grazing lobe. */\n"
"    float finish = (1.0-smoothstep(0.34,0.57,(hi-lo)/(hi+0.035)))*(1.0-dmask)*(1.0-bcov);\n"
"    finish = lerp(finish,steel,ws0.y);\n"
"    float sheenMask = finish*finish * grazing * smoothstep(0.45,0.88,facetN.y)\n"
"                     * (1.0-smoothstep(0.72,0.94,rough));\n"
"    float3 sheen = 0;\n"
"    float3 droplets = 0;\n"
"    float3 sh = 0;\n"
"    [loop] for (int li = sunDir.w>0 ? -1 : 0; li < (int)ws1.w; ++li) {\n"
"      float4 emitter = li<0 ? sunDir : ws2[max(li,0)];\n"
"      float4 lightRGB = li<0 ? sunRGB : ws3[max(li,0)];\n"
"      if (emitter.w > 0.0) {\n"
"        float3 toLight = li<0 ? emitter.xyz : emitter.xyz-P;\n"
"        float invDistance = rsqrt(max(dot(toLight,toLight),1e-8));\n"
"        float3 L = toLight*invDistance;\n"
"        float radius = min(0.25,lightRGB.w*invDistance);\n"
"        float3 delta = max(dot(L,ray),0.0)*ray-L;\n"
"        L += delta*saturate(radius*rsqrt(max(dot(delta,delta),1e-7)));\n"
"        L *= rsqrt(max(dot(L,L),1e-8));\n"
"        if (dot(ng,L) <= 0.0) continue;                       /* behind the surface: every term below is times nL */\n"
"        float3 halfDir = L+Vv;\n"
"        float halfLen2 = dot(halfDir,halfDir);\n"
"        halfDir *= rsqrt(max(halfLen2,1e-7));\n"
"        float nL = saturate(dot(ng,L)), nH = saturate(dot(ng,halfDir));\n"
"        float denom = 1.0 + nH*nH*(alpha*alpha-1.0);\n"
"        float norm = alpha/(alpha+0.5*radius);\n"
"        float D = 0.31831*alpha*alpha*norm*norm/(denom*denom);\n"
"        /* Correlated Smith visibility and Schlick Fresnel at the half vector. */\n"
"        float smithL = sqrt(alpha2+(1.0-alpha2)*nL*nL);\n"
"        float vis = 0.5/max(nL*smithV + nv*smithL,1e-5);\n"
"        float fc = 1.0-saturate(dot(Vv,halfDir));\n"
"        float fc2 = fc*fc;\n"
"        float3 F = lerp(f0,1.0,fc2*fc2*fc);\n"
"        float stable = smoothstep(0.002,0.055,halfLen2);\n"
"        float power = emitter.w;\n"
"        float shoulder = power/(1.0+0.10*max(power-1.45,0.0));\n"
"        sh += lightRGB.rgb * shoulder * F * (nL*D*vis*stable);\n"
"        /* A wider gold lobe around the specular core, only on African metal. */\n"
"        if (li<0 && lightRGB.b<.2) {\n"
"          float fringe = exp2(-28.0*(1.0-nH))*steel*stable*nL;\n"
"          sh += float3(1,.57,.035)*power*fringe*.22;\n"
"        }\n"
"        if (liquid > 0.0) {\n"
"          /* Rounded beads catch overhead sources away from a flat mirror angle. */\n"
"          float curve = saturate((nH-0.18)/(0.82+radius));\n"
"          float bead = curve*curve * liquid * nL * stable;\n"
"          droplets += lightRGB.rgb * shoulder * bead * (0.16 + 0.84*F);\n"
"        }\n"
"        if (sheenMask > 0.0) {\n"
"          float3 source = emitter.xyz;\n"
"          float elevation = dot(source,wrR[2].xyz)*rsqrt(max(dot(source,source),1e-6));\n"
"          float above = smoothstep(0.35,0.89,elevation);\n"
"          float offset = dot(across,halfDir)/(0.104+0.32*radius+0.08*alpha);\n"
"          float band = rcp(1.0+offset*offset);\n"
"          float weight = sheenMask*above*band*band*stable*smoothstep(0.0,0.45,nL);\n"
"          float3 grazingF = lerp(max(f0,0.115*finish),1.0,fc2*fc2*fc);\n"
"          float core = smoothstep(1.45,6.0,power)*band*band;\n"
"          sheen = max(sheen,lightRGB.rgb * shoulder * grazingF * ((1.85+2.8*core)*weight));\n"
"          if (li<0 && lightRGB.b<.2) {\n"
"            float edge = band*(1.0-band)*sheenMask*above*stable*smoothstep(0.0,.45,nL);\n"
"            sh += float3(1,.61,.04)*power*edge*.16;\n"
"          }\n"
"        }\n"
"      }\n"
"    }\n"
"    sh = max(sh+droplets,sheen)*0.24;\n"
"    if (ws0.z > 0.5) {\n"
"      float3 worldRay = float3(dot(wrR[0].xyz,ray),dot(wrR[1].xyz,ray),dot(wrR[2].xyz,ray));\n"
"      float3 indirect = wrCube.SampleLevel(sme, worldRay, 0.55+rough*3.45).rgb;\n"
"      /* Analytic split-sum BRDF fit (Lazarov/Karis), with ordinary cube mips. */\n"
"      float4 fit = rough*float4(-1,-0.0275,-0.572,0.022)+float4(1,0.0425,1.04,-0.04);\n"
"      float a004 = min(fit.x*fit.x,exp2(-9.28*nv))*fit.x+fit.y;\n"
"      float2 ab = float2(-1.04,1.04)*a004+fit.zw;\n"
"      sh += 0.32*indirect*max(f0*ab.x+ab.y,0.0);\n"
"    }\n"
"    if (wp3.w>0.5 && wp1.w>0.5) {\n"
"      float2 reflectedUV = 0.5 + float2(ray.x,-ray.y)*0.48;\n"
"      float3 scene = txe.SampleLevel(sme,reflectedUV,1.0+5.5*widthHD).rgb;\n"
"      float response = lerp(0.55,0.09,widthHD)*(0.35+0.65*pow(saturate(1.0-nv),3.0));\n"
"      sh += scene*scene*response*hdMask;\n"
"    }\n"
"    sh *= occlusion*occlusion*ws1.y*(1.0-0.76*dmask)*(1.0+0.28*film);\n"
"    rgb *= lerp(1.0, ws0.w, hdMask);\n"
"    /* One exposure for all channels preserves the emitter tint. */\n"
"    sh /= 1.0 + max(sh.r,max(sh.g,sh.b))*1.25;\n"
"    rgb = ws1.z > 0.5 ? sqrt(sh) : sqrt(max(rgb*rgb+sh,0.0));\n"
"    if (mosin.w>0.5 && uv.x>1.9) {\n"
"      float2 disc = (uv-float2(2.5,.5))/.42;\n"
"      float3 glance = normalize(ray+float3(disc*.48,0));\n"
"      float3 worldDir = float3(dot(wrR[0].xyz,glance),dot(wrR[1].xyz,glance),dot(wrR[2].xyz,glance));\n"
"      float3 lens = float3(.055,.095,.11);\n"
"      if (ws0.z>.5) lens += wrCube.SampleLevel(sme,worldDir,1).rgb*.85;\n"
"      else if (wp1.w>.5) lens += txe.SampleLevel(sme,saturate(.5+glance.xy*float2(.42,-.42)),2).rgb*.7;\n"
"      rgb = lens*float3(.72,.93,1)*(1-.52*smoothstep(.65,1,length(disc)));\n"
"    }\n"
"    if (hdFinish && ws1.z <= 0.5) {\n"
"      float3 stain = bcol * (1.0 + 0.18*bfresh*fres*facing);\n"
"      rgb = lerp(rgb, stain, saturate(bcov));\n"
"    }\n"
"  }\n"
"  if (wp4.z > 0.5 && cw > 0.0) {   /* WATER LENS DROPS on the surface: the picture under each drop bent and flipped (the texture read at a shifted spot), a dark upper rim, a bright lower one, a highlight */\n"
"    float2 o = float2(tvw.x, -tvw.y) / 1.1;                  /* the drop's slope in screen axes (y down), like the screen lens' map */\n"
"    float ol = length(o); if (ol > 1.0) o /= ol;\n"
"    float zz = sqrt(max(0.0, 1.0 - dot(o, o)));\n"
"    float3 t0 = tx0.SampleGrad(sm0, uv, gx, gd).rgb;\n"
"    float3 t1 = tx0.SampleGrad(sm0, uv - a.tilt * (0.012 * wp5.z), gx, gd).rgb;\n"
"    float3 tt = rgb * clamp((t1 + 0.04) / (t0 + 0.04), 0.45, 2.2);\n"
"    float3 nn = normalize(float3(o, zz + 0.12));\n"
"    float3 Hn = normalize(normalize(float3(-0.5, -0.6, 0.65)) + float3(0.0, 0.0, 1.0));\n"
"    float sp1 = pow(max(dot(nn, Hn), 0.0), 60.0);\n"
"    float sp2 = pow(max(dot(nn, normalize(float3(0.55, 0.5, 0.6) + float3(0.0, 0.0, 1.0))), 0.0), 30.0) * 0.25;\n"
"    float rimv = pow(1.0 - zz, 2.0);\n"
"    float up = saturate(-o.y * 1.2 + 0.2), dn = saturate(o.y * 1.2 + 0.2);\n"
"    tt *= 1.0 - saturate(0.55 * wp5.y) * rimv * (0.2 + 0.8 * up);\n"
"    tt += tt * rimv * dn * 0.8;\n"
"    tt += float3(0.82, 0.9, 1.0) * rimv * rimv * dn * 0.12 * wp5.x;\n"
"    tt += float3(1, 1, 1) * (sp1 * 0.8 + sp2 * 0.3) * wp5.x * saturate(el * 3.0 + 0.25);\n"
"    rgb = lerp(rgb, tt, cw);\n"
"  }\n"
"  if(wp5.w>.001){\n"
"    float crystals=wfbm(uv*58+seed)*.42+wfbm(uv*14+seed)*.58;\n"
"    float cover=smoothstep(.79-.42*wp5.w,.95-.42*wp5.w,crystals);\n"
"    float3 snowTint=lerp(float3(.82,.90,.98),float3(1,.78,.57),saturate((envA.r-envA.b)*2));\n"
"    float sparkle=pow(saturate(wvn(uv*270)*1.03),26)*saturate(el*1.7)*(.5+.5*sin(wp0.w*5+crystals*140));\n"
"    rgb=lerp(rgb,snowTint*saturate(.29+el*.85)+sparkle*.26,cover*.84);\n"
"  }\n"
"  return float4(rgb, col.a);\n"
"}\n"
"#else\n"
"/* The lean variant: rain on soldiers (WPN_LEAN). Only the water: the whole body darkens a little, drops and runners where the texels are big\n"
"   enough on the screen to see them (they fade out by themselves with distance: one drop is about 2-3 pixels at 4 m), a dark rim and a soft\n"
"   bright core. No light, no environment, no blood: wp0.w seconds, wp1.z wetness, wp4.y uv scale (soldier atlases cover the whole body). */\n"
"float4 wpn_post(float4 col, float4 sp, float2 uv, float3 base) {\n"
"  uv *= wp4.y;\n"
"  float2 gx = ddx(uv), gd = ddy(uv);\n"
"  float wet = saturate(wp1.z);\n"
"  float px = max(length(gx), length(gd));            /* uv per screen pixel */\n"
"  float vis = 1.0 - smoothstep(0.004, 0.012, px);    /* drops are smaller than a pixel beyond this: leave them out */\n"
"  float3 rgb = col.rgb * (1.0 - 0.14 * wet);\n"
"  if (vis > 0.0) {\n"
"    bool alongU = abs(gd.x) > abs(gd.y);\n"
"    float gsg = (alongU ? gd.x : gd.y) >= 0.0 ? 1.0 : -1.0;\n"
"    float2 pb = uv * 0.4;\n"
"    float2 pr = (alongU ? float2(uv.y, -gsg * uv.x) : float2(uv.x, -gsg * uv.y)) * 0.4;\n"
"    WAcc a; a.cov = 0; a.ring = 0; a.tilt = float2(0, 0);\n"
"    WAcc ar; ar.cov = 0; ar.ring = 0; ar.tilt = float2(0, 0);\n"
"    wbeads(pb, wp0.w, wet, a); wrunners(pr, wp0.w, wet, ar);\n"
"    float cov = saturate(max(a.cov, ar.cov)) * vis;\n"
"    float ring = max(a.ring, ar.ring) * vis;\n"
"    rgb *= 1.0 - 0.30 * ring;\n"
"    rgb = lerp(rgb, rgb * 1.22 + 0.025, cov * (1.0 - ring) * 0.7);\n"
"  }\n"
"  return float4(rgb, col.a);\n"
"}\n"
"#endif\n";

/* The vertex shader turns surface pixels into clip space with the vertex's
 * own w, so the hardware interpolates the texture coordinates perspective-
 * correctly exactly as the software path does (s/w, t/w, 1/w, divide).
 * Colours and fog are interpolated linearly in screen space there, hence
 * noperspective.
 *
 * The pixel shader is nv2a_rc_run (nv2a_combiner.c) over the decoded program
 * in PSC: same register file, same input mapping (clamp, scale, bias), same
 * output scale/bias and clamps, same final combiner. Keep the two in step. */
#include "port_color.h"
static const char k_hlsl[] =
"cbuffer VSC : register(b0) { float4 vsc; };\n"
"struct VI { float4 pos:POSITION; float4 d0:COLOR0; float4 d1:COLOR1;\n"
"  float4 fog:TEXCOORD4; float4 t0:TEXCOORD0; float4 t1:TEXCOORD1;\n"
"  float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; };\n"
"struct VO { float4 pos:SV_Position; noperspective float4 d0:COLOR0;\n"
"  noperspective float4 d1:COLOR1; noperspective float4 fog:TEXCOORD4;\n"
"  float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2;\n"
"  float4 t3:TEXCOORD3; };\n"
"VO vsmain(VI i) {\n"
"  VO o; float w = i.pos.w;\n"
"  o.pos = float4((i.pos.x * vsc.x * 2.0 - 1.0) * w,\n"
"                 (1.0 - i.pos.y * vsc.y * 2.0) * w, i.pos.z * vsc.z * w, w);\n"
"  o.d0 = i.d0; o.d1 = i.d1; o.fog = i.fog;\n"
"  o.t0 = i.t0; o.t1 = i.t1; o.t2 = i.t2; o.t3 = i.t3; return o;\n"
"}\n"
"cbuffer PSC : register(b1) {\n"
"  int4 misc;   /* stages, mux_msb, stage0_on, has_final */\n"
"  int4 misc2;  /* fflags, use_rc, alpha_test, alpha_func */\n"
"  int4 misc3;  /* alpha_ref, clip_plane_mode, stage_program, textured */\n"
"  float4 fogc; float4 fc0; float4 fc1;\n"
"  float4 c0[8]; float4 c1[8];\n"
"  int4 fl[8];      /* fl, afl, dst ab|cd<<4|sum<<8, alpha dst */\n"
"  float4 outm[8];  /* pre, mul, apre, amul */\n"
"  int4 inreg[72];  /* reg, rep */\n"
"  float4 inmap[72];/* lo, hi, s, b */\n"
"  float4 tscale[4];/* coordinate scale x y, z: texture valid, w: alpha 1 */\n"
"  float4 wpn;      /* x: weapon lighting strength (0 = a normal draw) */\n"
"};\n"
"Texture2D tx0 : register(t0); Texture2D tx1 : register(t1);\n"
"Texture2D tx2 : register(t2); Texture2D tx3 : register(t3);\n"
"SamplerState sm0 : register(s0); SamplerState sm1 : register(s1);\n"
"SamplerState sm2 : register(s2); SamplerState sm3 : register(s3);\n"
"static float4 R[16];\n"
"float rcmap(int i, float x) { float4 m = inmap[i];\n"
"  float p = x < m.x ? m.x : x; p = p > m.y ? m.y : p; return m.z * p + m.w; }\n"
"float3 rcrgb(int i) { int4 d = inreg[i]; float4 r = R[d.x];\n"
"  if (d.y != 0) { float a = rcmap(i, r.w); return float3(a, a, a); }\n"
"  return float3(rcmap(i, r.x), rcmap(i, r.y), rcmap(i, r.z)); }\n"
"float rcalpha(int i) { int4 d = inreg[i]; float4 r = R[d.x];\n"
"  return rcmap(i, d.y == 1 ? r.w : r.z); }\n"
"float3 rcres3(float3 x, float pre, float mul) { return clamp((x + pre) * mul, -1.0, 1.0); }\n"
"float rcres(float x, float pre, float mul) { return clamp((x + pre) * mul, -1.0, 1.0); }\n"
"float4 samp(int st, float2 uv) {\n"
"  if (st == 0) return tx0.Sample(sm0, uv);\n"
"  if (st == 1) return tx1.Sample(sm1, uv);\n"
"  if (st == 2) return tx2.Sample(sm2, uv);\n"
"  return tx3.Sample(sm3, uv); }\n"
"float4 psmain(VO i) : SV_Target {\n"
"  float4 tc[4] = { i.t0, i.t1, i.t2, i.t3 };\n"
"  float4 t[4]; bool kill = false; int st, s, j;\n"
"  [unroll] for (st = 0; st < 4; st++) {\n"
"    int mode = (misc3.z >> (st * 5)) & 31; float4 c = tc[st];\n"
"    float4 o = float4(0, 0, 0, 0);\n"
"    if (misc2.y == 0 && st == 0) mode = 1;\n"
"    if (mode == 0) o = float4(0, 0, 0, 1);\n"
"    else if (mode == 1 || mode == 2 || mode == 3) {\n"
"      float q = (mode == 3 || c.w == 0.0 || misc2.y == 0) ? 1.0 : c.w;\n"
"      float2 uv = c.xy / q * tscale[st].xy;\n"
"      o = tscale[st].z > 0.0 ? samp(st, uv) : float4(1, 1, 1, 1);\n"
"      if (tscale[st].w > 0.0) o.w = 1.0;\n"
"    } else if (mode == 4) o = saturate(c);\n"
"    else if (mode == 5) {\n"
"      [unroll] for (j = 0; j < 4; j++) {\n"
"        int ge = (misc3.y >> (st * 4 + j)) & 1;\n"
"        if (ge != 0 ? c[j] >= 0.0 : c[j] < 0.0) kill = true; }\n"
"    }\n"
"    t[st] = o;\n"
"  }\n"
"  if (kill) discard;\n"
"  float4 col;\n"
"  if (misc2.y == 0) {\n"
"    col = i.d0; if (misc3.w != 0) col *= t[0];\n"
"  } else {\n"
"    [unroll] for (j = 0; j < 16; j++) R[j] = float4(0, 0, 0, 0);\n"
"    R[3] = float4(fogc.xyz, i.fog.x); R[4] = i.d0; R[5] = i.d1;\n"
"    R[8] = t[0]; R[9] = t[1]; R[10] = t[2]; R[11] = t[3];\n"
"    R[12].w = misc.z != 0 ? t[0].w : 1.0;\n"
"    [loop] for (s = 0; s < misc.x; s++) {\n"
"      R[1] = c0[s]; R[2] = c1[s];\n"
"      bool mux = misc.y != 0 ? R[12].w >= 0.5 : (((int)(R[12].w * 255.0)) & 1) != 0;\n"
"      int b = s * 8;\n"
"      float3 A = rcrgb(b), B = rcrgb(b + 1), C = rcrgb(b + 2), D = rcrgb(b + 3);\n"
"      float aA = rcalpha(b + 4), aB = rcalpha(b + 5);\n"
"      float aC = rcalpha(b + 6), aD = rcalpha(b + 7);\n"
"      int f = fl[s].x, af = fl[s].y; float4 om = outm[s];\n"
"      float dab = dot(A, B), dcd = dot(C, D);\n"
"      float3 pab = (f & 2) != 0 ? float3(dab, dab, dab) : A * B;\n"
"      float3 pcd = (f & 1) != 0 ? float3(dcd, dcd, dcd) : C * D;\n"
"      float3 sum = (f & 4) != 0 ? (mux ? pcd : pab) : pab + pcd;\n"
"      float3 ab = rcres3(pab, om.x, om.y), cd = rcres3(pcd, om.x, om.y);\n"
"      float3 ms = rcres3(sum, om.x, om.y);\n"
"      float apab = aA * aB, apcd = aC * aD;\n"
"      float asum = (af & 4) != 0 ? (mux ? apcd : apab) : apab + apcd;\n"
"      float aab = rcres(apab, om.z, om.w), acd = rcres(apcd, om.z, om.w);\n"
"      float ams = rcres(asum, om.z, om.w);\n"
"      int dst = fl[s].z, adst = fl[s].w; int d;\n"
"      d = dst & 15; if (d != 0) { R[d].xyz = ab; if ((f & 0x80) != 0) R[d].w = ab.z; }\n"
"      d = (dst >> 4) & 15; if (d != 0) { R[d].xyz = cd; if ((f & 0x40) != 0) R[d].w = cd.z; }\n"
"      d = (dst >> 8) & 15; if (d != 0) R[d].xyz = ms;\n"
"      d = adst & 15; if (d != 0) R[d].w = aab;\n"
"      d = (adst >> 4) & 15; if (d != 0) R[d].w = acd;\n"
"      d = (adst >> 8) & 15; if (d != 0) R[d].w = ams;\n"
"      R[0] = float4(0, 0, 0, 0);\n"
"    }\n"
"    if (misc.w != 0) {\n"
"      int ff = misc2.x;\n"
"      R[1] = fc0; R[2] = fc1;\n"
"      float3 va = (ff & 0x40) != 0 ? 1.0 - R[5].xyz : R[5].xyz;\n"
"      float3 vb = (ff & 0x20) != 0 ? 1.0 - R[12].xyz : R[12].xyz;\n"
"      R[14] = float4((ff & 0x80) != 0 ? saturate(va + vb) : va + vb, 0);\n"
"      float3 E = rcrgb(64), F = rcrgb(65); R[15] = float4(E * F, 0);\n"
"      float3 A = rcrgb(66), B = rcrgb(67), C = rcrgb(68), D = rcrgb(69);\n"
"      col = float4(D + C * (1.0 - A) + B * A, rcalpha(70));\n"
"    } else {\n"
"      col = R[12];\n"
"    }\n"
"  }\n"
"  col = saturate(col);\n"
"  if (misc2.z != 0) {\n"
"    int v = (int)(col.w * 255.0 + 0.5), r = misc3.x & 255, fn = misc2.w;\n"
"    bool ok = fn == 0x209 ? max(col.r, max(col.g, col.b)) > 1.5 / 255.0 : fn == 0x20A ? max(col.r, max(col.g, col.b)) * col.w > 1.5 / 255.0 :\n"
"      fn == 0x200 ? false : fn == 0x201 ? v < r : fn == 0x202 ? v == r :\n"
"      fn == 0x203 ? v <= r : fn == 0x204 ? v > r : fn == 0x205 ? v != r :\n"
"      fn == 0x206 ? v >= r : true;\n"
"    if (!ok) discard;\n"
"  }\n"
"  if (wpn.x < 0 || wpn.x == 1.25 || wpn.x == 2.25)\n"
PORT_COLOR("t[0]")
"  return col;\n"
"}\n";

/* Must match PSC above, field for field. */
typedef struct {
    int32_t misc[4], misc2[4], misc3[4];
    float fogc[4], fc0[4], fc1[4];
    float c0[8][4], c1[8][4];
    int32_t fl[8][4];
    float outm[8][4];
    int32_t inreg[72][4];
    float inmap[72][4];
    float tscale[4][4];
    float wpn[4];                     /* x: weapon lighting strength; 0 for every other draw */
    float plx0[4];                    /* parallax: tan half fov across, down, render target width, height */
    float plx1[4];                    /* parallax: x depth in metres, y level (0 = not a parallax draw), z fade distance, w debug colours */
    float plx2[4];                    /* parallax: x 1 = a height map (<hash>_h.png in mods\textures) is bound at t5; z 1 = a material map is bound at t6 and the shader writes the shine target (SV_Target1; "gloss" in the code, it holds 1 - rough); w = PBR forward flags: 1 emissive map at t8, 2 normal map at t7 */
    float pbr[4];                     /* xyz: the sun toward the light in view space (x right, y up, z forward), w: normal map strength */
} PSConsts;

/* ---- pixel shaders specialised per combiner setup ---------------------------
 *
 * psmain interprets the register combiners for every pixel: a loop over the
 * stages, each input read from a register file indexed at run time, which
 * on the GPU lives in local memory. At 640x480 that was 40% of an RTX 4060,
 * and at three times the resolution the GPU was saturated at 30 fps; with
 * the combiners bypassed the same frames ran at 60 fps on 39%. So each
 * distinct setup -- stage count, which register feeds which input, the
 * output routing, the texture stage modes -- gets its own shader, written
 * out straight-line from the same rules psmain follows; the numbers that
 * change from draw to draw (constant colours, input mappings, texture
 * scales, the alpha reference) stay in the PSC buffer. A new setup draws
 * with psmain while its shader compiles on a worker thread, and compiled
 * shaders are kept in shader_cache\ for the next run.
 * RECOMP_GPU_PS_SPECIAL=0 keeps psmain for everything. */

#define PSS_VERSION 2u                /* bump when the generator changes (and the name in pss_cache_path: 2 = "ps2_"). 2 (2026-12-23): the input and output mappings, which
                                       * are one of eight and one of six fixed ones, are written into the shader as numbers instead of being read and worked out for every pixel */
#define PLX_VERSION 7u           /* bump when k_plx_hlsl and its bodies change (2: SV_Position.w is the clip w, not 1/w) */
#define GLOSS_VERSION 3u        /* bump when the gloss output of pss_source changes (3: green = metallic, material map is BGRA) */
#include "stalingrad_tree.h"
#define PBR_VERSION 4u          /* bump when k_pbr_hlsl or the emissive / normal code of pss_source changes */
#define PSS_SLOTS 4096
#define PSS_KEY_MAX 256

typedef struct {
    uint64_t hash;
    uint32_t nkey;
    uint32_t *key;
    ID3D11PixelShader *volatile ps;
    volatile LONG state;              /* 0 free, 1 queued, 2 ready, 3 failed */
} PsSpec;
static PsSpec s_pss[PSS_SLOTS];
static int s_pss_on = -1;

typedef struct { int slot; int pre; char *src; } PsJob;   /* pre: queued by the shader preload (counted, not logged one by one) */
#define PSS_JOBS 512
static PsJob s_pss_q[PSS_JOBS];
static volatile LONG s_pss_head, s_pss_tail;
static HANDLE s_pss_event;
static CRITICAL_SECTION s_pss_lock;
static volatile LONG s_pre_fed, s_pre_done;    /* shader preload: jobs queued / finished */

/* Which of the eight input mappings (rc_in, nv2a_combiner.c) this is; 8 = none of them (then the shader reads it from the buffer, as before). */
static uint32_t pss_map_id(const float m[4])
{
    static const float t[8][4] = { { 0, 1e30f, 1, 0 }, { 0, 1, -1, 1 }, { 0, 1e30f, 2, -1 }, { 0, 1e30f, -2, 1 },
                                   { 0, 1e30f, 1, -0.5f }, { 0, 1e30f, -1, 0.5f }, { -1e30f, 1e30f, 1, 0 }, { -1e30f, 1e30f, -1, 0 } };
    uint32_t i;
    for (i = 0; i < 8; i++)
        if (m[0] == t[i][0] && m[1] == t[i][1] && m[2] == t[i][2] && m[3] == t[i][3])
            return i;
    return 8;
}
/* and which of the six output mappings (rc_out); 6 = none of them */
static uint32_t pss_out_id(const float m[2])
{
    static const float t[6][2] = { { 0, 1 }, { -0.5f, 1 }, { 0, 2 }, { -0.5f, 2 }, { 0, 4 }, { 0, 0.5f } };
    uint32_t i;
    for (i = 0; i < 6; i++)
        if (m[0] == t[i][0] && m[1] == t[i][1])
            return i;
    return 6;
}

/* The structural part of a PSC block. */
static uint32_t pss_key(const PSConsts *pc, uint32_t *k)
{
    uint32_t n = 0, s, i, st;
    int use_rc = pc->misc2[1] != 0;
    k[n++] = PSS_VERSION;
    k[n++] = (uint32_t)use_rc;
    k[n++] = (uint32_t)pc->misc3[2];            /* stage modes */
    k[n++] = (uint32_t)pc->misc3[1];            /* texkill comparisons */
    k[n++] = (uint32_t)pc->misc3[3];            /* textured */
    k[n++] = (uint32_t)pc->misc2[2];            /* alpha test on */
    if (pc->misc2[2] != 0)
        k[n++] = 0x5A4B0000u | (uint32_t)pc->misc2[3];      /* the comparison itself is written into the shader (0x209, 0x20A: the "draws nothing here" tests) */
    if (pc->wpn[0] > 0.0f)
        k[n++] = 0x57504C00u | WPN_VERSION | (pc->wpn[0] > 1.5f ? 0x80u : 0u);   /* a weapon variant (wpn.x 2 = the lean rain one on soldiers): every other draw keeps its key (and cached shader) */
    if (pc->wpn[0]<0 || pc->wpn[0]==1.25f || pc->wpn[0]==2.25f)
        k[n++] = 0x504F5202u;
    if (pc->wpn[3] > 0.0f)
        k[n++] = 0x424C4D02u;                /* the bloom glow draw (dithered) */
    if (pc->wpn[3] < 0.0f)
        k[n++] = 0x50494301u;                /* ground pickup */
    if (pc->plx1[1] > 0.0f)
        k[n++] = 0x504C5800u | (PLX_VERSION << 4) | (uint32_t)pc->plx1[1] | (pc->plx2[0] > 0.0f ? 0x80000000u : 0u);   /* a parallax variant (the level sets how many steps are compiled in; bit 31 = with a height map) */
    if (pc->plx2[2] > 0.0f)
        k[n++] = 0x474C5300u | GLOSS_VERSION;    /* a gloss variant: writes the gloss target */
    if (pc->plx2[3] > 0.0f)
        k[n++] = 0x50425200u | (PBR_VERSION << 4) | ((uint32_t)pc->plx2[3] & 15u);   /* emissive, normal, tree wind, tree colour */
    for (st = 0; st < 4; st++)
        k[n++] = (pc->tscale[st][2] > 0.0f ? 1u : 0u) | (pc->tscale[st][3] > 0.0f ? 2u : 0u);
    if (use_rc) {
        uint32_t ns = (uint32_t)pc->misc[0] > 8 ? 8 : (uint32_t)pc->misc[0];
        k[n++] = ns;
        k[n++] = (uint32_t)pc->misc[1];         /* mux msb */
        k[n++] = (uint32_t)pc->misc[2];         /* stage 0 alpha */
        k[n++] = (uint32_t)pc->misc[3];         /* final combiner */
        k[n++] = (uint32_t)pc->misc2[0];        /* final flags */
        for (s = 0; s < ns; s++) {
            for (i = 0; i < 4; i++)
                k[n++] = (uint32_t)pc->fl[s][i];
            for (i = 0; i < 8; i++)
                k[n++] = (uint32_t)pc->inreg[s * 8 + i][0] | ((uint32_t)pc->inreg[s * 8 + i][1] << 8) | (pss_map_id(pc->inmap[s * 8 + i]) << 16);
            k[n++] = pss_out_id(pc->outm[s]) | (pss_out_id(pc->outm[s] + 2) << 8);
        }
        if (pc->misc[3])
            for (i = 64; i < 71; i++)
                k[n++] = (uint32_t)pc->inreg[i][0] | ((uint32_t)pc->inreg[i][1] << 8) | (pss_map_id(pc->inmap[i]) << 16);
    }
    return n;
}

static uint64_t pss_hash(const uint32_t *k, uint32_t n)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t i;
    for (i = 0; i < n; i++) {
        h ^= k[i];
        h *= 1099511628211ull;
    }
    return h;
}

typedef struct { char *p; size_t n, cap; } Sb;
static void sb_add(Sb *b, const char *fmt, ...)
{
    va_list ap;
    int m;
    for (;;) {
        va_start(ap, fmt);
        m = vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
        va_end(ap);
        if (m >= 0 && (size_t)m < b->cap - b->n) {
            b->n += (size_t)m;
            return;
        }
        b->cap = b->cap * 2 + 4096;
        b->p = (char *)realloc(b->p, b->cap);
    }
}

static const char k_pss_head[] =
"struct VO { float4 pos:SV_Position; noperspective float4 d0:COLOR0;\n"
"  noperspective float4 d1:COLOR1; noperspective float4 fog:TEXCOORD4;\n"
"  float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2;\n"
"  float4 t3:TEXCOORD3; };\n"
"cbuffer PSC : register(b1) {\n"
"  int4 misc; int4 misc2; int4 misc3;\n"
"  float4 fogc; float4 fc0; float4 fc1;\n"
"  float4 c0[8]; float4 c1[8];\n"
"  int4 fl[8]; float4 outm[8];\n"
"  int4 inreg[72]; float4 inmap[72];\n"
"  float4 tscale[4];\n"
"  float4 wpn;\n"
"  float4 plx0;\n"
"  float4 plx1;\n"
"  float4 plx2;\n"
"  float4 pbr;\n"
"};\n"
"Texture2D tx0 : register(t0); Texture2D tx1 : register(t1);\n"
"Texture2D tx2 : register(t2); Texture2D tx3 : register(t3);\n"
"SamplerState sm0 : register(s0); SamplerState sm1 : register(s1);\n"
"SamplerState sm2 : register(s2); SamplerState sm3 : register(s3);\n"
"float rcmap(int i, float x) { float4 m = inmap[i];\n"
"  float p = x < m.x ? m.x : x; p = p > m.y ? m.y : p; return m.z * p + m.w; }\n"
"float3 rcres3(float3 x, float pre, float mul) { return clamp((x + pre) * mul, -1.0, 1.0); }\n"
"float rcres(float x, float pre, float mul) { return clamp((x + pre) * mul, -1.0, 1.0); }\n";

/* PARALLAX (walls, floors, ground: the opaque world draws, see nv2a_pb_exec.c plx_batch). The game has no height maps, so the height is
 * the picture's own brightness (dark = deep: mortar, cracks, gaps between stones). The surface frame needs no tangents: the view
 * position is rebuilt from SV_Position (w = the view depth itself: measured on WARP and on hardware, a pixel shader gets the clip w, not
 * 1/w; wpn_post above still divides by it, its look was tuned that way and is left alone) and the tan of the half fov, the screen derivatives of the position and of
 * the uv give the metres per uv step along u and v (Tu, Tv), and the eye ray D enters the surface at an angle: going down by d metres
 * along the normal moves the ray by d * (D / cosA + N) in the surface plane, which in uv is s * d, s found from Tu, Tv (least squares).
 * Low: one height sample, shifted once (offset limiting). Medium / High: a linear search through the layers (8 / 16 steps) and a
 * blend between the last two (parallax occlusion mapping). Only stage 0's sample moves. Fades out with distance; the sample uses the
 * original uv's gradients so the mip level stays right and there is no seam where the loop branches.
 * Bump PLX_VERSION whenever this text changes. */
static const char k_plx_hlsl[] =
"static float4 plx_dbg = float4(0, 0, 0, 0);            /* debug colour (RECOMP_PARALLAX_DEBUG=1): which way plx_uv left */\n"
"#ifdef PLX_HMAP\n"
"Texture2D txh : register(t5);                          /* the height map of this texture (mods\\heights) */\n"
"#endif\n"
"/* height 1 = the surface, lower = sunk. With a height map: its red channel. Without: only texels darker than the local average (cracks, mortar, grain) sink */\n"
"float plx_h(float2 uv, float2 gx, float2 gy, float avg) {\n"
"#ifdef PLX_HMAP\n"
"  return txh.SampleGrad(sm0, uv, gx, gy).r;\n"
"#else\n"
"  float4 c = tx0.SampleGrad(sm0, uv, gx * 3.0, gy * 3.0);       /* a smoothed picture: grain and dirt must not become holes */\n"
"  return 1.0 - saturate((avg - dot(c.rgb, float3(0.299, 0.587, 0.114))) * 2.2);\n"
"#endif\n"
"}\n"
"float2 plx_uv(float2 uv, float2 gx, float2 gy, float3 dPx, float3 dPy, float3 P, float depth) {\n"
"  float fade = saturate((plx1.z - depth) / (plx1.z * 0.4));\n"
"  float det = gx.x * gy.y - gx.y * gy.x;\n"
"  float3 N = cross(dPx, dPy);\n"
"  float nl = length(N);\n"
"  if (fade <= 0.0) { plx_dbg = float4(1, 0, 0, 1); return uv; }\n"
"  if (nl < 1e-12) { plx_dbg = float4(0, 1, 0, 1); return uv; }\n"
"  if (abs(det) < 1e-14) { plx_dbg = float4(0, 0, 1, 1); return uv; }\n"
"  N /= nl;\n"
"  if (dot(N, P) > 0.0) N = -N;\n"
"  float3 Tu = (gy.y * dPx - gx.y * dPy) / det, Tv = (-gy.x * dPx + gx.x * dPy) / det;\n"
"  float3 D = normalize(P);\n"
"  float cosA = max(-dot(D, N), 0.18);\n"
"  float3 dl = D / cosA + N;                             /* per metre of depth */\n"
"  float a = dot(Tu, Tu), b = dot(Tu, Tv), c = dot(Tv, Tv);\n"
"  float id = a * c - b * b;\n"
"  if (abs(id) < 1e-18) { plx_dbg = float4(1, 1, 0, 1); return uv; }\n"
"  float2 r = float2(dot(Tu, dl), dot(Tv, dl));\n"
"  float2 s = float2(c * r.x - b * r.y, a * r.y - b * r.x) / id;   /* uv shift per metre of depth */\n"
"  float dmax = plx1.x * fade;\n"
"  float2 sm = s * dmax;\n"
"  float ml = length(sm), lim = plx2.y;                  /* never move more than this fraction of the texture (RECOMP_PARALLAX_LIM) */\n"
"  if (ml > lim) s *= lim / ml;\n"
"  float4 bs = tx0.SampleGrad(sm0, uv, gx, gy);\n"
"  if (bs.a < 0.95) { plx_dbg = float4(1, 0.5, 0, 1); return uv; }   /* see-through here (wire, leaves, glass): leave it */\n"
"  float avg = dot(tx0.SampleGrad(sm0, uv, gx * 12.0, gy * 12.0).rgb, float3(0.299, 0.587, 0.114));\n"
"  plx_dbg = float4(saturate(ml * 20.0), 0.0, saturate(depth / 30.0), 1);   /* red: the shift asked for (full = 5 % of the texture), blue: distance */\n";

/* the rest of plx_uv, by level (pss_source adds the closing brace) */
static const char k_plx_low[] =
"  return uv + s * ((1.0 - plx_h(uv, gx, gy, avg)) * dmax);\n";
static const char k_plx_pom[] =
"  float2 cur = uv, prv = uv;\n"
"  float ld = 1.0 / %d.0, cl = 0.0, dl_ = 1.0 - plx_h(cur, gx, gy, avg), pdl = dl_;\n"
"  float2 stp = s * dmax * ld;\n"
"  [loop] for (int k = 0; k < %d; k++) {\n"
"    if (cl >= dl_) break;\n"
"    prv = cur; pdl = dl_;\n"
"    cur += stp;\n"
"    dl_ = 1.0 - plx_h(cur, gx, gy, avg);\n"
"    cl += ld;\n"
"  }\n"
"  if (cl < dl_) return cur;\n"
"  float aft = dl_ - cl, bef = pdl - (cl - ld), den = aft - bef;\n"
"  float wgt = abs(den) > 1e-5 ? saturate(aft / den) : 0.0;\n"
"  return prv * wgt + cur * (1.0 - wgt);\n";

/* NORMAL MAPS (<hash>_n.png in mods\textures, OpenGL style: green = up in the picture): the game lights its world in the vertices, so there is no
 * light to bend. What the map can do is shade the baked colour the way a sun from pbr.xyz (the contact shadows' light, view space) would:
 * the factor is the wrapped N.L with the map's normal over the same with the surface's own normal, kept near 1 and faded out with distance.
 * The surface frame needs no tangents (as in plx_uv): the screen derivatives of the view position and of the uv give the metres per uv step
 * along u and v. Bump PBR_VERSION whenever this text changes. */
static const char k_pbr_hlsl[] =
"Texture2D txn : register(t7);                           /* the normal map of this texture (mods\\textures\\PBR\\normal) */\n"
"float pbr_bump(float2 uv, float2 gx, float2 gy, float3 dPx, float3 dPy, float3 P) {\n"
"  float det = gx.x * gy.y - gx.y * gy.x;\n"
"  float3 Ng = cross(dPx, dPy);\n"
"  float nl = length(Ng);\n"
"  if (nl < 1e-12 || abs(det) < 1e-14) return 1.0;\n"
"  Ng /= nl;\n"
"  if (dot(Ng, P) > 0.0) Ng = -Ng;\n"
"  float3 Tu = (gy.y * dPx - gx.y * dPy) / det, Tv = (-gy.x * dPx + gx.x * dPy) / det;\n"
"  Tu -= Ng * dot(Tu, Ng); Tv -= Ng * dot(Tv, Ng);\n"
"  float lu = length(Tu), lv = length(Tv);\n"
"  if (lu < 1e-9 || lv < 1e-9) return 1.0;\n"
"  Tu /= lu; Tv /= lv;\n"
"  float3 n = txn.SampleGrad(sm0, uv, gx, gy).xyz * 2.0 - 1.0;\n"
"  n.xy *= abs(pbr.w);\n"
"  float3 Np = normalize(Tu * n.x - Tv * n.y + Ng * max(n.z, 0.05));\n"
"  float3 L = normalize(pbr.xyz);\n"
"  float fg = 0.25 + 0.75 * saturate(dot(Ng, L) * 0.8 + 0.2), fp = 0.25 + 0.75 * saturate(dot(Np, L) * 0.8 + 0.2);\n"
"  float fade = saturate((40.0 - P.z) / 15.0);\n"
"  return lerp(1.0, clamp(fp / fg, 0.4, 2.0), fade);\n"
"}\n";

/* Input i's mapping of one channel, written out: the clamp and the scale and bias rcmap would read from inmap[i]. */
static const char *pss_mapped(const PSConsts *pc, int i, int reg, char ch, char *o, size_t on)
{
    static const char *const f[8] = { "(%s < 0.0 ? 0.0 : %s)", "(1.0 - (%s < 0.0 ? 0.0 : %s > 1.0 ? 1.0 : %s))", "(2.0 * (%s < 0.0 ? 0.0 : %s) - 1.0)",
                                      "(1.0 - 2.0 * (%s < 0.0 ? 0.0 : %s))", "((%s < 0.0 ? 0.0 : %s) - 0.5)", "(0.5 - (%s < 0.0 ? 0.0 : %s))", "%s", "(-%s)" };
    uint32_t id = pss_map_id(pc->inmap[i]);
    char v[8];
    if (id >= 8)
        snprintf(o, on, "rcmap(%d, r%d.%c)", i, reg, ch);
    else {
        snprintf(v, sizeof v, "r%d.%c", reg, ch);
        snprintf(o, on, f[id], v, v, v);
    }
    return o;
}
/* the output's bias, scale and clamp (rcres / rcres3) of value v, written out */
static const char *pss_out(const float m[2], const char *v, const char *pre, const char *mul, int wide, char *o, size_t on)
{
    static const char *const f[6] = { "clamp(%s, -1.0, 1.0)", "clamp(%s - 0.5, -1.0, 1.0)", "clamp(%s * 2.0, -1.0, 1.0)", "clamp((%s - 0.5) * 2.0, -1.0, 1.0)",
                                      "clamp(%s * 4.0, -1.0, 1.0)", "clamp(%s * 0.5, -1.0, 1.0)" };
    uint32_t id = pss_out_id(m);
    if (id >= 6)
        snprintf(o, on, "%s(%s, om.%s, om.%s)", wide ? "rcres3" : "rcres", v, pre, mul);
    else
        snprintf(o, on, f[id], v);
    return o;
}

/* An RGB input i (rcrgb), an alpha one (rcalpha). */
static void pss_rgb(Sb *b, const PSConsts *pc, int i, const char *name)
{
    int reg = pc->inreg[i][0] & 15;
    char x[96], y[96], z[96];
    if (pc->inreg[i][1] != 0)
        sb_add(b, "  float3 %s = (%s).xxx;\n", name, pss_mapped(pc, i, reg, 'w', x, sizeof x));
    else
        sb_add(b, "  float3 %s = float3(%s, %s, %s);\n", name, pss_mapped(pc, i, reg, 'x', x, sizeof x),
               pss_mapped(pc, i, reg, 'y', y, sizeof y), pss_mapped(pc, i, reg, 'z', z, sizeof z));
}
static void pss_alpha(Sb *b, const PSConsts *pc, int i, const char *name)
{
    int reg = pc->inreg[i][0] & 15;
    char x[96];
    sb_add(b, "  float %s = %s;\n", name, pss_mapped(pc, i, reg, pc->inreg[i][1] == 1 ? 'w' : 'z', x, sizeof x));
}

static char *pss_source(const PSConsts *pc)
{
    Sb b = { NULL, 0, 0 };
    int use_rc = pc->misc2[1] != 0, st, s, j, plx, gloss = pc->plx2[2] > 0.0f;
    int pbrf = (int)pc->plx2[3], emis = (pbrf & 1) != 0, nrm = (pbrf & 2) != 0, usg = gloss || emis || nrm;
    int ns = pc->misc[0] > 8 ? 8 : pc->misc[0];
    static const char comp[4] = { 'x', 'y', 'z', 'w' };

    sb_add(&b, "%s", k_pss_head);
    if (pc->wpn[0] > 0.0f) {
        if (pc->wpn[0] > 1.5f)
            sb_add(&b, "#define WPN_LEAN 1\n");
        sb_add(&b, "%s", k_wpn_hlsl);
    }
    plx = (int)pc->plx1[1];
    if (plx > 0) {
        if (pc->plx2[0] > 0.0f)
            sb_add(&b, "#define PLX_HMAP 1\n");
        sb_add(&b, "%s", k_plx_hlsl);
        if (plx == 1)
            sb_add(&b, "%s", k_plx_low);
        else {
            int ns = plx == 2 ? 8 : 16;
            sb_add(&b, k_plx_pom, ns, ns);
        }
        sb_add(&b, "}\n");
    }
    if (nrm)
        sb_add(&b, "%s", k_pbr_hlsl);
    if (emis)
        sb_add(&b, "Texture2D txe : register(t8);                           /* the emissive picture of this texture (mods\\textures\\PBR\\emissive) */\n");
    if (gloss)
        sb_add(&b, "Texture2D txg : register(t6);                           /* the material map of this texture: red = gloss, green = metallic */\n"
                   "float4 psmain(VO i, out float4 gl : SV_Target1) : SV_Target {\n"
                   "  float2 guv = float2(0, 0);\n");
    else {
        sb_add(&b, "float4 psmain(VO i) : SV_Target {\n");
        if (usg)
            sb_add(&b, "  float2 guv = float2(0, 0);\n");
    }
    if (nrm)
        sb_add(&b, "  float nb = 1.0;\n");
    sb_add(&b, "  float4 t0 = 0, t1 = 0, t2 = 0, t3 = 0; bool kill = false;\n");
    for (st = 0; st < 4; st++) {
        int mode = (pc->misc3[2] >> (st * 5)) & 31;
        if (!use_rc && st == 0)
            mode = 1;
        if (mode == 0)
            sb_add(&b, "  t%d = float4(0, 0, 0, 1);\n", st);
        else if (mode >= 1 && mode <= 3) {
            if (mode == 3 || !use_rc)
                sb_add(&b, "  { float q = 1.0;\n");
            else
                sb_add(&b, "  { float q = i.t%d.w == 0.0 ? 1.0 : i.t%d.w;\n", st, st);
            if (st == 0 && (pbrf & 4))
                sb_add(&b, "    float2 treeUV = i.t0.xy / q * tscale[0].xy;\n"
                           "    float2 f = frac(treeUV); float phase = -plx1.w;\n"
                           "    float bend = txn.SampleLevel(sm0, treeUV, 5.0).a;\n"
                           "    float crown = 1.0-smoothstep(0.03,0.74,f.y);\n"
                           "    float edge = smoothstep(0.0,0.035,min(f.x,1.0-f.x));\n"
                           "    float lean = ddx(treeUV.x) < 0 ? plx1.z : -plx1.z;\n"   /* + = towards screen right, the way the snow goes */
                           "    treeUV.x += edge*(0.003*crown+0.006*bend)*(lean+plx1.x*(sin(phase+2*f.y)+0.32*sin(3*phase+8*f.x+5*f.y)));\n");
            if (pc->tscale[st][2] > 0.0f && st == 0 && plx > 0 && !(pbrf & 4))
                sb_add(&b, "    float2 uv0 = i.t0.xy / q * tscale[0].xy, gx0 = ddx(uv0), gy0 = ddy(uv0);\n"
                           "    float pd = max(i.pos.w, 1e-6);\n"
                           "    float3 pP = float3((i.pos.x / plx0.z * 2.0 - 1.0) * plx0.x, (1.0 - i.pos.y / plx0.w * 2.0) * plx0.y, 1.0) * pd;\n"
                           "    float3 pdx = ddx(pP), pdy = ddy(pP);\n"
                           "    float2 puv = plx_uv(uv0, gx0, gy0, pdx, pdy, pP, pd);\n"
                           "    %s%st0 = tx0.SampleGrad(sm0, puv, gx0, gy0); }\n", usg ? "guv = puv; " : "",
                       nrm ? "nb = pbr_bump(puv, gx0, gy0, pdx, pdy, pP); " : "");
            else if (pc->tscale[st][2] > 0.0f) {
                if (st == 0 && (pbrf & 4))
                    sb_add(&b, "    guv = treeUV;\n");
                else if (st == 0 && usg)
                    sb_add(&b, "    guv = i.t0.xy / q * tscale[0].xy;\n");
                if (st == 0 && nrm)
                    sb_add(&b, "    float2 uv0 = guv, gx0 = ddx(uv0), gy0 = ddy(uv0);\n"
                               "    float pd = max(i.pos.w, 1e-6);\n"
                               "    float3 pP = float3((i.pos.x / plx0.z * 2.0 - 1.0) * plx0.x, (1.0 - i.pos.y / plx0.w * 2.0) * plx0.y, 1.0) * pd;\n"
                               "    nb = pbr_bump(uv0, gx0, gy0, ddx(pP), ddy(pP), pP);\n");
                if (st == 0 && (pbrf & 4))
                    sb_add(&b, "    t0 = tx0.Sample(sm0, guv); }\n");
                else sb_add(&b, "    t%d = tx%d.Sample(sm%d, i.t%d.xy / q * tscale[%d].xy); }\n",
                       st, st, st, st, st);
            }
            else
                sb_add(&b, "    t%d = float4(1, 1, 1, 1); }\n", st);
            if (pc->tscale[st][3] > 0.0f)
                sb_add(&b, "  t%d.w = 1.0;\n", st);
        } else if (mode == 4)
            sb_add(&b, "  t%d = saturate(i.t%d);\n", st, st);
        else if (mode == 5) {
            for (j = 0; j < 4; j++) {
                int ge = (pc->misc3[1] >> (st * 4 + j)) & 1;
                sb_add(&b, "  if (i.t%d.%c %s 0.0) kill = true;\n", st, comp[j], ge ? ">=" : "<");
            }
        }
    }
    if (pbrf & 8)   /* TREE PAGE: brightness (plx2.x) and tone (plx2.y: natural, warm, cold, green, frosty) of the tree's picture, before the fog */
        sb_add(&b, "  { static const float4 tk[5] = { float4(1,1,1,1), float4(1.12,1.0,0.82,1), float4(0.85,0.97,1.18,1), float4(0.88,1.10,0.82,1), float4(1.06,1.09,1.14,0.35) };\n"
                   "    float4 k = tk[(int)plx2.y];\n"
                   "    t0.rgb = saturate(lerp(dot(t0.rgb, float3(0.299,0.587,0.114)).xxx, t0.rgb, k.w) * k.rgb * plx2.x); }\n");
    sb_add(&b, "  if (kill) discard;\n  float4 col;\n");
    if (!use_rc) {
        sb_add(&b, "  col = i.d0;\n");
        if (pc->misc3[3] != 0)
            sb_add(&b, "  col *= t0;\n");
    } else {
        sb_add(&b, "  float4 r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0, r5 = 0, r6 = 0, r7 = 0;\n"
                   "  float4 r8 = 0, r9 = 0, r10 = 0, r11 = 0, r12 = 0, r13 = 0, r14 = 0, r15 = 0;\n"
                   "  r3 = float4(fogc.xyz, i.fog.x); r4 = i.d0; r5 = i.d1;\n"
                   "  r8 = t0; r9 = t1; r10 = t2; r11 = t3;\n");
        sb_add(&b, "  r12.w = %s;\n", pc->misc[2] != 0 ? "t0.w" : "1.0");
        for (s = 0; s < ns; s++) {
            int f = pc->fl[s][0], af = pc->fl[s][1], dst = pc->fl[s][2], adst = pc->fl[s][3];
            int base = s * 8, d;
            char oa[80], ob[80], oc[80];
            sb_add(&b, "  { r1 = c0[%d]; r2 = c1[%d];\n", s, s);
            sb_add(&b, "  bool mux = %s;\n", pc->misc[1] != 0 ? "r12.w >= 0.5"
                                                         : "(((int)(r12.w * 255.0)) & 1) != 0");
            pss_rgb(&b, pc, base + 0, "A");
            pss_rgb(&b, pc, base + 1, "B");
            pss_rgb(&b, pc, base + 2, "C");
            pss_rgb(&b, pc, base + 3, "D");
            pss_alpha(&b, pc, base + 4, "aA");
            pss_alpha(&b, pc, base + 5, "aB");
            pss_alpha(&b, pc, base + 6, "aC");
            pss_alpha(&b, pc, base + 7, "aD");
            sb_add(&b, "  float4 om = outm[%d];\n", s);
            sb_add(&b, "  float3 pab = %s;\n", (f & 2) ? "dot(A, B).xxx" : "A * B");
            sb_add(&b, "  float3 pcd = %s;\n", (f & 1) ? "dot(C, D).xxx" : "C * D");
            sb_add(&b, "  float3 sum = %s;\n", (f & 4) ? "(mux ? pcd : pab)" : "pab + pcd");
            sb_add(&b, "  float3 ab = %s, cd = %s;\n"
                       "  float3 ms = %s;\n"
                       "  float apab = aA * aB, apcd = aC * aD;\n", pss_out(pc->outm[s], "pab", "x", "y", 1, oa, sizeof oa),
                       pss_out(pc->outm[s], "pcd", "x", "y", 1, ob, sizeof ob), pss_out(pc->outm[s], "sum", "x", "y", 1, oc, sizeof oc));
            sb_add(&b, "  float asum = %s;\n", (af & 4) ? "(mux ? apcd : apab)" : "apab + apcd");
            sb_add(&b, "  float aab = %s, acd = %s;\n"
                       "  float ams = %s;\n", pss_out(pc->outm[s] + 2, "apab", "z", "w", 0, oa, sizeof oa),
                       pss_out(pc->outm[s] + 2, "apcd", "z", "w", 0, ob, sizeof ob), pss_out(pc->outm[s] + 2, "asum", "z", "w", 0, oc, sizeof oc));
            d = dst & 15;
            if (d) {
                sb_add(&b, "  r%d.xyz = ab;\n", d);
                if (f & 0x80) sb_add(&b, "  r%d.w = ab.z;\n", d);
            }
            d = (dst >> 4) & 15;
            if (d) {
                sb_add(&b, "  r%d.xyz = cd;\n", d);
                if (f & 0x40) sb_add(&b, "  r%d.w = cd.z;\n", d);
            }
            d = (dst >> 8) & 15;
            if (d) sb_add(&b, "  r%d.xyz = ms;\n", d);
            d = adst & 15;
            if (d) sb_add(&b, "  r%d.w = aab;\n", d);
            d = (adst >> 4) & 15;
            if (d) sb_add(&b, "  r%d.w = acd;\n", d);
            d = (adst >> 8) & 15;
            if (d) sb_add(&b, "  r%d.w = ams;\n", d);
            sb_add(&b, "  r0 = float4(0, 0, 0, 0); }\n");
        }
        if (pc->misc[3] != 0) {
            int ff = pc->misc2[0];
            sb_add(&b, "  { r1 = fc0; r2 = fc1;\n");
            sb_add(&b, "  float3 va = %s, vb = %s;\n",
                   (ff & 0x40) ? "1.0 - r5.xyz" : "r5.xyz",
                   (ff & 0x20) ? "1.0 - r12.xyz" : "r12.xyz");
            sb_add(&b, "  r14 = float4(%s, 0);\n", (ff & 0x80) ? "saturate(va + vb)" : "va + vb");
            pss_rgb(&b, pc, 64, "E");
            pss_rgb(&b, pc, 65, "F");
            sb_add(&b, "  r15 = float4(E * F, 0);\n");
            pss_rgb(&b, pc, 66, "A");
            pss_rgb(&b, pc, 67, "B");
            pss_rgb(&b, pc, 68, "C");
            pss_rgb(&b, pc, 69, "D");
            pss_alpha(&b, pc, 70, "aG");
            sb_add(&b, "  col = float4(D + C * (1.0 - A) + B * A, aG); }\n");
        } else
            sb_add(&b, "  col = r12;\n");
    }
    if (nrm)
        sb_add(&b, "  col.rgb *= nb;\n"
                   "  if (pbr.w < 0.0) col.rgb = lerp(col.rgb, float3(1.0, 0.0, 1.0), 0.45);   /* RECOMP_PBR_DEBUG=1: a normal-mapped surface turns magenta */\n");
    if (emis)
        sb_add(&b, "  col.rgb += txe.Sample(sm0, guv).rgb;\n"
                   "  if (pbr.w < 0.0) col.rgb = lerp(col.rgb, float3(0.0, 1.0, 1.0), 0.45);   /* RECOMP_PBR_DEBUG=1: an emissive-mapped surface turns cyan */\n");
    if (pc->wpn[0]<0 || pc->wpn[0]==1.25f || pc->wpn[0]==2.25f)
        sb_add(&b, PORT_COLOR("t0"));
    if (pc->wpn[0] > 0.0f)
        sb_add(&b, "  col = wpn_post(col, i.pos, i.t0.xy * tscale[0].xy, t0.rgb);\n");
    if (pc->wpn[3] < 0.0f)
        sb_add(&b, "  col.rgb += (-wpn.w) * (0.55 + 0.45 * t0.rgb) * float3(1.0, 0.96, 0.82);\n");
    if (pc->wpn[3] > 0.0f)
        /* The blend is src alpha / one: what is added to the scene is rgb * a. Make that a whole number of 1/255 steps,
         * rounded up or down by chance in proportion to the fraction (the noise is per pixel and moves every frame), then
         * send it with alpha 1: the glow keeps its average, the steps of its 8-bit picture turn into fine grain. wpn.y is
         * the Bloom setting's strength, wpn.z a phase that changes every frame, wpn.w one texel of the glow picture.
         * Before that the glow is smoothed over a few texels (nine taps, 1.5 texels apart, weights 1-2-1 each way): the
         * game's blur chain leaves a ripple one texel wide in it, which is what shows as vertical bands round a small
         * bright object in the dark; the smoothing keeps the glow's brightness and removes the ripple. */
        sb_add(&b, "  { float q = %s;\n"
                   "    float2 uv = i.t0.xy / q * tscale[0].xy; float h = wpn.w * 1.5;\n"
                   "    float3 acc = 0; float ws = 0;\n"
                   "    [unroll] for (int gy = -1; gy <= 1; gy++) [unroll] for (int gx = -1; gx <= 1; gx++) {\n"
                   "      float w = (gx == 0 ? 2.0 : 1.0) * (gy == 0 ? 2.0 : 1.0);\n"
                   "      float4 sm = tx0.Sample(sm0, uv + float2(gx, gy) * h);\n"
                   "      acc += w * sm.rgb * sm.a; ws += w; }\n"
                   "    float3 v = acc / ws * i.d0.rgb * i.d0.a * wpn.y * 255.0;\n"
                   "    float n = frac(52.9829189 * frac(dot(i.pos.xy + wpn.z, float2(0.06711056, 0.00583715))));\n"
                   "    col = float4(floor(v + n) / 255.0, 1.0); }\n",
                   use_rc ? "(i.t0.w == 0.0 ? 1.0 : i.t0.w)" : "1.0");
    if (plx > 0)
        sb_add(&b, "  if (plx1.w > 0.5 && plx_dbg.w > 0.0) col = float4(plx_dbg.rgb, 1.0);\n");
    sb_add(&b, "  col = saturate(col);\n");
    if (pc->misc2[2] != 0)
    {
        static const char *const cmp[8] = { "false", "v < r", "v == r", "v <= r", "v > r", "v != r", "v >= r", "true" };
        int fn = pc->misc2[3];
        sb_add(&b, "  { int v = (int)(col.w * 255.0 + 0.5), r = misc3.x & 255;\n"
                   "  bool ok = %s;\n"
                   "  if (!ok) discard; }\n", fn == 0x209 ? "max(col.r, max(col.g, col.b)) > 1.5 / 255.0" :
                   fn == 0x20A ? "max(col.r, max(col.g, col.b)) * col.w > 1.5 / 255.0" : fn >= 0x200 && fn < 0x208 ? cmp[fn - 0x200] : "true");
    }
    if (gloss)   /* the gloss target: red = the map's gloss at this pixel (after any parallax shift), green = view depth (the shine pass trusts it only where it matches the depth buffer), alpha = 1 on solid texels (the blend of the draw then overwrites) */
        sb_add(&b, "  float2 mg = txg.Sample(sm0, guv).rg;\n"
                   "  gl = float4(mg.x, 1.0 - i.pos.z, mg.y, t0.a >= 0.95 ? 1.0 : 0.0);\n");
    sb_add(&b, "  return col;\n}\n");
    return b.p;
}

static void pss_cache_path(char *out, size_t n, uint64_t h)
{
    snprintf(out, n, "shader_cache\\ps2_%016llx.cso", (unsigned long long)h);
}

static DWORD WINAPI pss_worker(LPVOID unused)
{
    (void)unused;
    for (;;) {
        PsJob job;
        int have = 0, more = 0;
        WaitForSingleObject(s_pss_event, INFINITE);
        for (;;) {
            EnterCriticalSection(&s_pss_lock);
            have = s_pss_tail != s_pss_head;
            if (have) {
                job = s_pss_q[s_pss_tail % PSS_JOBS];
                s_pss_tail++;
                more = s_pss_tail != s_pss_head;
            }
            LeaveCriticalSection(&s_pss_lock);
            if (!have)
                break;
            if (more)
                SetEvent(s_pss_event);        /* the event is auto-reset: wake the next worker (the shader preload runs several) */
            {
                PsSpec *e = &s_pss[job.slot];
                ID3D11PixelShader *ps = NULL;
                char path[64];
                FILE *f;
                DWORD t_start = GetTickCount();
                int from_cache = 0;
                pss_cache_path(path, sizeof path, e->hash);
                if ((f = fopen(path, "rb")) != NULL) {
                    long sz;
                    void *buf;
                    fseek(f, 0, SEEK_END);
                    sz = ftell(f);
                    fseek(f, 0, SEEK_SET);
                    buf = sz > 0 ? malloc((size_t)sz) : NULL;
                    if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz)
                        ID3D11Device_CreatePixelShader(s_dev, buf, (SIZE_T)sz, NULL, &ps);
                    free(buf);
                    fclose(f);
                }
                if (!ps) {
                    ID3DBlob *code = NULL, *err = NULL;
                    HRESULT hr = D3DCompile(job.src, strlen(job.src), "nv2a_ps", NULL, NULL,
                                            "psmain", "ps_5_0",
                                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
                    if (SUCCEEDED(hr)
                        && SUCCEEDED(ID3D11Device_CreatePixelShader(
                               s_dev, ID3D10Blob_GetBufferPointer(code),
                               ID3D10Blob_GetBufferSize(code), NULL, &ps))) {
                        CreateDirectoryA("shader_cache", NULL);
                        if ((f = fopen(path, "wb")) != NULL) {
                            fwrite(ID3D10Blob_GetBufferPointer(code), 1,
                                   ID3D10Blob_GetBufferSize(code), f);
                            fclose(f);
                        }
                    } else {
                        static int shown;
                        if (shown++ < 4)
                            fprintf(stderr, "[NV2A-GPU] combiner shader failed (0x%08lX)%s%s\n%s\n",
                                    (unsigned long)hr, err ? ":\n" : "",
                                    err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "",
                                    job.src);
                    }
                    if (code) ID3D10Blob_Release(code);
                    if (err) ID3D10Blob_Release(err);
                }
                free(job.src);
                e->ps = ps;
                {   /* [PSCOMP]: when a pixel shader setup was first seen and how long its own shader took to come */
                    static volatile LONG n_shown;
                    from_cache = ps != NULL && GetTickCount() - t_start < 15;
                    if (!job.pre && InterlockedIncrement(&n_shown) <= 400)
                        fprintf(stderr, "[PSCOMP] t=%lu %016llx %s in %lu ms (queue %ld)\n", (unsigned long)GetTickCount(),
                                (unsigned long long)e->hash, ps ? "ready" : "FAILED",
                                (unsigned long)(GetTickCount() - t_start), (long)(s_pss_head - s_pss_tail));
                }
                (void)from_cache;
                InterlockedExchange(&e->state, ps ? 2 : 3);
                if (job.pre)
                    InterlockedIncrement(&s_pre_done);
            }
        }
    }
    return 0;
}

/* ---- shader preload ---------------------------------------------------------
 * A setup the game has never drawn before costs a compile (hundreds of ms on a worker thread) and meanwhile the heavy generic
 * psmain draws it: that is the slow patch and the pop-in on a first visit. Every new setup is therefore also written to
 * shader_cache\setups.bin (its PSConsts block, a few KB; no compiled code, so the file is safe to ship: each PC compiles
 * its own). RECOMP_SHADER_PRELOAD (Recomp Settings "Shader preload"): 0 off, 1 on (default): every shader in shader_cache is
 * made at once on a few threads, and the setups with no cached shader are queued a few per frame, while the logos and menus play. */
#define PSM_MAGIC 0x314D5350u                       /* "PSM1" */
static int s_pre_mode = -1;
static volatile LONG s_pre_req;
static int s_pre_loaded, s_pre_active, s_psm_ok = -1, s_pre_workers;
static PSConsts *s_pre_buf;
static uint32_t s_pre_n, s_pre_next;
static DWORD s_pre_t0;
extern void recomp_osd_show(const char *msg);

/* The cached shaders themselves (shader_cache\ps_<hash>.cso): the preload makes every one of them a ready shader before the first frame,
 * found later by the hash of a setup (the file name). Sorted by hash, never changed after the scan; only ps is filled in by the loaders. */
typedef struct { uint64_t hash; ID3D11PixelShader *volatile ps; } CsoEnt;
static CsoEnt *s_cso;
static uint32_t s_cso_n;
static volatile LONG s_cso_idx, s_cso_done;
static uint64_t *s_psm_h;                          /* hashes of the setups already in setups.bin */
static uint32_t s_psm_hn, s_psm_hcap;

static int cso_cmp(const void *a, const void *b)
{
    uint64_t x = ((const CsoEnt *)a)->hash, y = ((const CsoEnt *)b)->hash;
    return x < y ? -1 : x > y;
}

static CsoEnt *cso_find(uint64_t h)
{
    uint32_t lo = 0, hi = s_cso_n;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (s_cso[mid].hash == h)
            return &s_cso[mid];
        if (s_cso[mid].hash < h)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

/* the shaders an older version of the generator made (ps_<hash>.cso, 2026-12-23): never asked for again, only read at every start */
static void cso_drop_old(void)
{
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA("shader_cache\\ps_*.cso", &fd);
    unsigned n = 0;
    if (hf == INVALID_HANDLE_VALUE)
        return;
    do {
        char path[96];
        unsigned long long h;
        if (strlen(fd.cFileName) == 23 && sscanf(fd.cFileName, "ps_%16llx.cso", &h) == 1) {
            snprintf(path, sizeof path, "shader_cache\\%s", fd.cFileName);
            n += DeleteFileA(path) != 0;
        }
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    fprintf(stderr, "[PSPRE] %u shaders of an older version removed from shader_cache (they are made again)\n", n);
}

static void cso_scan(void)
{
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA("shader_cache\\ps2_*.cso", &fd);
    uint32_t cap = 0;
    if (hf == INVALID_HANDLE_VALUE)
        return;
    do {
        unsigned long long h;
        char tail;
        if (sscanf(fd.cFileName, "ps2_%16llx.cs%c", &h, &tail) == 2 && tail == 'o') {
            if (s_cso_n == cap) {
                CsoEnt *b;
                cap = cap ? cap * 2 : 256;
                b = (CsoEnt *)realloc(s_cso, cap * sizeof *b);
                if (!b)
                    break;
                s_cso = b;
            }
            s_cso[s_cso_n].hash = (uint64_t)h;
            s_cso[s_cso_n].ps = NULL;
            s_cso_n++;
        }
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    if (s_cso_n > 1)
        qsort(s_cso, s_cso_n, sizeof *s_cso, cso_cmp);
}

static DWORD WINAPI cso_worker(LPVOID unused)
{
    (void)unused;
    for (;;) {
        uint32_t i = (uint32_t)InterlockedIncrement(&s_cso_idx) - 1;
        char path[64];
        FILE *f;
        if (i >= s_cso_n)
            break;
        pss_cache_path(path, sizeof path, s_cso[i].hash);
        if ((f = fopen(path, "rb")) != NULL) {
            long sz;
            void *buf;
            fseek(f, 0, SEEK_END);
            sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            buf = sz > 0 ? malloc((size_t)sz) : NULL;
            if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
                ID3D11PixelShader *ps = NULL;
                ID3D11Device_CreatePixelShader(s_dev, buf, (SIZE_T)sz, NULL, &ps);
                s_cso[i].ps = ps;
            }
            free(buf);
            fclose(f);
        }
        InterlockedIncrement(&s_cso_done);
    }
    return 0;
}

static void pss_init(void)
{
    if (s_pss_on >= 0)
        return;
    {
        const char *v = getenv("RECOMP_GPU_PS_SPECIAL");
        s_pss_on = !(v && v[0] == '0');
    }
    if (s_pss_on) {
        InitializeCriticalSection(&s_pss_lock);
        s_pss_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        CloseHandle(CreateThread(NULL, 0, pss_worker, NULL, 0, NULL));
    }
}

/* The setups file: checked once per run (a file from another PSConsts layout is dropped), then appended to. */
static void psm_hash_add(uint64_t h)
{
    if (s_psm_hn == s_psm_hcap) {
        uint64_t *b = (uint64_t *)realloc(s_psm_h, (s_psm_hcap ? s_psm_hcap * 2 : 512) * sizeof *b);
        if (!b)
            return;
        s_psm_h = b;
        s_psm_hcap = s_psm_hcap ? s_psm_hcap * 2 : 512;
    }
    s_psm_h[s_psm_hn++] = h;
}

/* Every setup of shader_cache\\setups.bin: how many (*out is malloc'd), -1 no file, -2 not one of ours (another version of PSConsts).
 * Up to 2026-12-23 the header was written again before every setup (a file opened for appending stands at 0 until the first write), so the
 * size never fitted and each run threw the file away: such a file is read as it is and written back right. */
static int psm_read(PSConsts **out)
{
    const size_t R = 8 + sizeof(PSConsts);
    /* a new player has no file yet: he starts with the list that comes with the port (never over his own) */
    FILE *f = (CreateDirectoryA("shader_cache", NULL), CopyFileA("mods\\recomp\\setups.bin", "shader_cache\\setups.bin", TRUE),
               fopen("shader_cache\\setups.bin", "rb"));
    uint32_t hd[2] = { PSM_MAGIC, (uint32_t)sizeof(PSConsts) };
    unsigned char *b = NULL;
    size_t sz, m, i;
    PSConsts *r = NULL;
    int n = -2;
    *out = NULL;
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    sz = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz >= 8 && sz < (64u << 20) && (b = (unsigned char *)malloc(sz)) != NULL && fread(b, 1, sz, f) == sz && !memcmp(b, hd, 8)) {
        m = sz % R ? 0 : sz / R;
        for (i = 1; i < m && !memcmp(b + i * R, hd, 8); i++) {}
        if (m > 1 && i == m) {
            if ((r = (PSConsts *)malloc(m * sizeof *r)) != NULL) {
                FILE *w;
                for (i = 0; i < m; i++)
                    memcpy(&r[i], b + i * R + 8, sizeof *r);
                n = (int)m;
                fclose(f);
                if ((f = w = fopen("shader_cache\\setups.bin", "wb")) != NULL) {
                    fwrite(hd, 4, 2, w);
                    fwrite(r, sizeof *r, m, w);
                }
                fprintf(stderr, "[PSPRE] setups.bin put right: %d setups\n", n);
            }
        } else if ((sz - 8) % sizeof(PSConsts) == 0) {
            n = (int)((sz - 8) / sizeof(PSConsts));
            if (n && (r = (PSConsts *)malloc(sz)) != NULL)
                memcpy(r, b + 8, sz - 8);
            else
                n = 0;
        }
    }
    if (f)
        fclose(f);
    free(b);
    *out = r;
    return n;
}

static void psm_append(const PSConsts *pc, uint64_t hash)
{
    FILE *f;
    uint32_t i;
    if (s_psm_ok == 0)
        return;
    if (s_psm_ok < 0) {
        PSConsts *r;
        int m, n;
        s_psm_ok = 1;
        CreateDirectoryA("shader_cache", NULL);
        n = psm_read(&r);
        for (m = 0; m < n; m++) {                  /* the setups already there: not written again on every run */
            uint32_t k[PSS_KEY_MAX], nk = pss_key(&r[m], k);
            psm_hash_add(pss_hash(k, nk));
        }
        free(r);
        if (n == -2)
            remove("shader_cache\\setups.bin");
    }
    for (i = 0; i < s_psm_hn; i++)
        if (s_psm_h[i] == hash)
            return;
    psm_hash_add(hash);
    if ((f = fopen("shader_cache\\setups.bin", "ab")) == NULL) {
        s_psm_ok = 0;
        return;
    }
    fseek(f, 0, SEEK_END);                 /* psm_read */
    if (ftell(f) <= 0) {
        uint32_t hd[2];
        hd[0] = PSM_MAGIC;
        hd[1] = (uint32_t)sizeof(PSConsts);
        fwrite(hd, 4, 2, f);
    }
    fwrite(pc, sizeof *pc, 1, f);
    fclose(f);
}

/* The shader for this PSC block: its own once compiled, psmain until then. pre = queued by the preload, which is not recorded again. */
static ID3D11PixelShader *pss_get(const PSConsts *pc, int pre)
{
    uint32_t k[PSS_KEY_MAX], n, i;
    uint64_t h;
    PsSpec *e = NULL;

    pss_init();
    if (!s_pss_on)
        return s_ps;
    n = pss_key(pc, k);
    h = pss_hash(k, n);
    for (i = 0; i < PSS_SLOTS; i++) {
        PsSpec *c = &s_pss[(h + i) & (PSS_SLOTS - 1)];
        if (!c->key) {
            e = c;
            break;
        }
        if (c->hash == h && c->nkey == n && !memcmp(c->key, k, n * 4)) {
            if (c->state == 2)
                return c->ps;
            return s_ps;                  /* queued, or failed */
        }
    }
    if (!e)
        return s_ps;                      /* table full */
    e->hash = h;
    e->nkey = n;
    e->key = (uint32_t *)malloc(n * 4);
    if (!e->key)
        return s_ps;
    memcpy(e->key, k, n * 4);
    e->state = 1;
    if (!pre)
        psm_append(pc, h);
    {
        CsoEnt *ce = s_cso_n ? cso_find(h) : NULL;   /* its shader was already made from shader_cache by the preload: no queue, no psmain frame */
        if (ce && ce->ps) {
            e->ps = ce->ps;
            e->state = 2;
            return ce->ps;
        }
    }
    EnterCriticalSection(&s_pss_lock);
    if (s_pss_head - s_pss_tail < PSS_JOBS) {
        s_pss_q[s_pss_head % PSS_JOBS].slot = (int)(e - s_pss);
        s_pss_q[s_pss_head % PSS_JOBS].pre = pre;
        s_pss_q[s_pss_head % PSS_JOBS].src = pss_source(pc);
        s_pss_head++;
        if (pre)
            s_pre_fed++;
    } else
        e->state = 3;
    LeaveCriticalSection(&s_pss_lock);
    SetEvent(s_pss_event);
    return s_ps;
}

static ID3D11PixelShader *pss_lookup(const PSConsts *pc)
{
    return pss_get(pc, 0);
}

static void psm_load(void)
{
    int n;
    if (s_pre_loaded)
        return;
    s_pre_loaded = 1;
    n = psm_read(&s_pre_buf);
    s_pre_n = n > 0 ? (uint32_t)n : 0;
}

/* Queues up to `budget` setups from the file (never more than a few dozen waiting at once); 1 while any is left or still compiling. */
static int pss_preload_pump(int budget)
{
    if (s_cso_done < (LONG)s_cso_n)         /* first the cached shaders; the setups below then find theirs ready */
        return 1;
    while (budget-- > 0 && s_pre_next < s_pre_n && s_pss_head - s_pss_tail < 48)
        pss_get(&s_pre_buf[s_pre_next++], 1);
    return s_pre_next < s_pre_n || s_pre_done < s_pre_fed;
}

static int s_pre_started;

static void pss_preload_begin(void)
{
    SYSTEM_INFO si;
    int nw, i;
    if (s_pre_active || s_pre_started)
        return;
    s_pre_started = 1;
    psm_load();
    cso_drop_old();
    cso_scan();
    pss_init();
    if (!s_pss_on || (!s_cso_n && !s_pre_n))
        return;
    GetSystemInfo(&si);
    nw = (int)si.dwNumberOfProcessors - 2;     /* parallel: a few threads, behind the game's own */
    nw = nw < 1 ? 1 : nw > 6 ? 6 : nw;
    s_pre_workers = nw;
    s_pre_t0 = GetTickCount();
    s_pre_active = 1;
    for (i = 0; s_cso_n && i < nw; i++) {
        HANDLE th = CreateThread(NULL, 0, cso_worker, NULL, 0, NULL);
        if (th) {
            SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(th);
        }
    }
    for (i = 1; s_pre_n && i < nw; i++) {      /* the setups with no cached shader are compiled by the same workers the draws use */
        HANDLE th = CreateThread(NULL, 0, pss_worker, NULL, 0, NULL);
        if (th) {
            SetThreadPriority(th, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(th);
        }
    }
    fprintf(stderr, "[PSPRE] preloading %u cached shaders and %u known setups on %d threads\n", (unsigned)s_cso_n, (unsigned)s_pre_n, nw);
}

static void pss_preload_progress(int final)
{
    char msg[48];
    long done = (long)s_cso_done + (long)s_pre_done, total = (long)s_cso_n + (long)(s_pre_fed > s_pre_done ? s_pre_fed : s_pre_done);
    if (final) {
        fprintf(stderr, "[PSPRE] %ld shaders ready in %lu ms\n", done, (unsigned long)(GetTickCount() - s_pre_t0));
        return;
    }
    snprintf(msg, sizeof msg, "Loading shaders %ld / %ld", done, total);
    recomp_osd_show(msg);
}

int nv2a_gpu_shader_preload_get(void)
{
    if (s_pre_mode < 0) {
        const char *e = getenv("RECOMP_SHADER_PRELOAD");
        s_pre_mode = e && *e ? atoi(e) != 0 : 1;     /* an old ini value of 2 (wait at start, removed) counts as On */
    }
    return s_pre_mode;
}

void nv2a_gpu_shader_preload_set(int m)
{
    nv2a_gpu_shader_preload_get();
    s_pre_mode = m != 0;
    if (s_pre_mode > 0)
        s_pre_req = 1;                       /* the GPU thread picks it up in nv2a_gpu_frame */
}

/* Every frame (a flag test while idle): starts a preload asked for from the menu, and feeds a running one. */
static void pss_preload_tick(void)
{
    if (s_pre_req) {
        s_pre_req = 0;
        pss_preload_begin();
    }
    if (!s_pre_active)
        return;
    if (s_pre_mode == 0) {
        s_pre_active = 0;
        return;
    }
    if (!pss_preload_pump(6)) {
        s_pre_active = 0;
        pss_preload_progress(1);
    }
}

/* Right after the GPU starts: the preload begins at once, and nv2a_gpu_frame feeds it while the logos and menus play. */
static void pss_preload_gate(void)
{
    if (nv2a_gpu_shader_preload_get() > 0)
        pss_preload_begin();
}

/* MATERIAL (PBR) MAPS: every <hash16>_h / _n / _r / _e / _m .png under mods\textures (height, normal, rough, emissive, metallic; any
 * subfolder, e.g. one per level) is read once, on the first world draw, and packed per texture into at most four views:
 *   h  t5  R8        the parallax height (red channel)
 *   m  t6  BGRA8     red = smoothness (1 - rough; else 0.5 = the default look), green = metallic. Mip chain.
 *   n  t7  BGRA8     the normal map (OpenGL style: green = up). Mip chain.
 *   e  t8  BGRA8     the emissive picture, added to the colour. Mip chain.
 * A draw whose stage-0 texture hash (or decoded-pixel hash) matches an entry binds those views; its shader variant reads them.
 * Restart to pick up new files. A texture with no file keeps today's shader: nothing here costs a frame for it. */
extern int pbrmap_scan(int kind, uint64_t *hashes, int max);
extern uint32_t *pbrmap_load(int kind, uint64_t hash, uint32_t *w, uint32_t *h);
#define PBR_MAX 512
#define PBR_TAB 2048                                      /* open-addressing table over the hashes (draws look up twice each) */
typedef struct { uint64_t hash; ID3D11ShaderResourceView *h, *m, *n, *e; int rough, metal; } PbrEnt;
static PbrEnt s_pbr[PBR_MAX];
static short s_pbr_tab[PBR_TAB];                          /* index + 1, 0 = empty */
static int s_pbr_n = -1;
static int s_pbr_need;                                    /* an emissive or normal map exists: the executor must mark world draws even with parallax and shine off */
static int s_pbr_cnt[5];
static volatile LONG s_pbr_done;                          /* pbr_load is over: pbrmap_index's list no longer changes (tree_tune.inl's worker) */

static ID3D11ShaderResourceView *pbr_mk_r8(const uint32_t *px, uint32_t w, uint32_t h)
{
    uint8_t *r8 = (uint8_t *)malloc((size_t)w * h);
    uint32_t j;
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA sd;
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    if (!r8)
        return NULL;
    for (j = 0; j < w * h; j++)
        r8[j] = (uint8_t)((px[j] >> 16) & 0xFF);
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sd.pSysMem = r8; sd.SysMemPitch = w; sd.SysMemSlicePitch = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, &sd, &tex))) {
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &srv)))
            srv = NULL;
        ID3D11Texture2D_Release(tex);
    }
    free(r8);
    return srv;
}

/* 0xAARRGGBB pixels (the caller keeps them) -> a BGRA8 texture with a box-filtered mip chain down to 1 x 1 */
static ID3D11ShaderResourceView *pbr_mk_rgba(const uint32_t *px, uint32_t w, uint32_t h)
{
    uint32_t lw, lh, lv = 0, tot = 0, off = 0, l, j;
    uint32_t lvw[16], lvh[16];
    uint32_t *all, *lvp[16];
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA sd[16];
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    for (lw = w, lh = h;; ) {
        lvw[lv] = lw; lvh[lv] = lh; tot += lw * lh; lv++;
        if ((lw == 1 && lh == 1) || lv >= 14)
            break;
        lw = lw > 1 ? lw / 2 : 1; lh = lh > 1 ? lh / 2 : 1;
    }
    all = (uint32_t *)malloc((size_t)tot * 4);
    if (!all)
        return NULL;
    for (l = 0; l < lv; l++) {
        lvp[l] = all + off;
        off += lvw[l] * lvh[l];
    }
    memcpy(lvp[0], px, (size_t)w * h * 4);
    for (l = 1; l < lv; l++) {
        uint32_t x, y;
        for (y = 0; y < lvh[l]; y++)
            for (x = 0; x < lvw[l]; x++) {
                uint32_t x0 = x * 2 < lvw[l - 1] ? x * 2 : lvw[l - 1] - 1, x1 = x * 2 + 1 < lvw[l - 1] ? x * 2 + 1 : x0;
                uint32_t y0 = y * 2 < lvh[l - 1] ? y * 2 : lvh[l - 1] - 1, y1 = y * 2 + 1 < lvh[l - 1] ? y * 2 + 1 : y0;
                uint32_t a = lvp[l - 1][y0 * lvw[l - 1] + x0], b = lvp[l - 1][y0 * lvw[l - 1] + x1];
                uint32_t c = lvp[l - 1][y1 * lvw[l - 1] + x0], d = lvp[l - 1][y1 * lvw[l - 1] + x1];
                uint32_t o = 0;
                int sh;
                for (sh = 0; sh < 32; sh += 8)
                    o |= (((a >> sh & 255u) + (b >> sh & 255u) + (c >> sh & 255u) + (d >> sh & 255u) + 2u) / 4u) << sh;
                lvp[l][y * lvw[l] + x] = o;
            }
    }
    for (j = 0; j < lv; j++) {
        sd[j].pSysMem = lvp[j]; sd[j].SysMemPitch = lvw[j] * 4; sd[j].SysMemSlicePitch = 0;
    }
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = lv; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, sd, &tex))) {
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &srv)))
            srv = NULL;
        ID3D11Texture2D_Release(tex);
    }
    free(all);
    return srv;
}

extern uint32_t *tree_png_load(const char *path, uint32_t *w, uint32_t *h);
#include "tree_tune.inl"

/* the red channel of a picture at normalised position (u, v), nearest texel; maps of one texture may differ in size */
static uint32_t pbr_red(const uint32_t *px, uint32_t pw, uint32_t ph, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t sx = (uint32_t)((uint64_t)x * pw / w), sy = (uint32_t)((uint64_t)y * ph / h);
    return (px[sy * pw + sx] >> 16) & 0xFF;
}

static void pbr_insert(uint64_t hash, int slot)
{
    uint32_t k = (uint32_t)((hash * 0x9E3779B97F4A7C15ull) >> 53) & (PBR_TAB - 1);
    while (s_pbr_tab[k])
        k = (k + 1) & (PBR_TAB - 1);
    s_pbr_tab[k] = (short)(slot + 1);
}

static PbrEnt *pbr_find1(uint64_t hash);

/* THE MAPS ON SEVERAL THREADS (2026-12-22): reading, decoding and shrinking the pictures (more than 100 with the trees, up to 2048 x 2048) was
 * the longest single stop of the render thread at start-up. Each texture's maps are built independently of the others (pbr_build), so all
 * cores share them; the entries, counters and table are then filled in the old order, so the result is the same. */
typedef struct { PbrEnt e; int got[5]; } PbrBuilt;
static uint64_t s_pb_hs[5][PBR_MAX], s_pb_all[PBR_MAX];
static int s_pb_cnt[5], s_pb_na;
static PbrBuilt *s_pb_out;
static volatile LONG s_pb_next;

static void pbr_build(int i)
{
    PbrEnt e;
    int has[5] = { 0, 0, 0, 0, 0 }, k, j;
    uint32_t *mp[5] = { 0, 0, 0, 0, 0 }, mw[5] = { 0 }, mh[5] = { 0 };
    PbrBuilt *o = &s_pb_out[i];
    memset(&e, 0, sizeof e);
    memset(o, 0, sizeof *o);
    e.hash = s_pb_all[i];
    for (k = 0; k < 5; k++)
        for (j = 0; j < s_pb_cnt[k]; j++)
            if (s_pb_hs[k][j] == s_pb_all[i])
                has[k] = 1;
    for (k = 0; k < 5; k++)
        if (has[k]) {
            mp[k] = pbrmap_load(k, s_pb_all[i], &mw[k], &mh[k]);
            if (mp[k] && (!mw[k] || !mh[k])) { free(mp[k]); mp[k] = NULL; }
        }
    if (mp[0]) {
        e.h = pbr_mk_r8(mp[0], mw[0], mh[0]);
        o->got[0] = e.h != NULL;
    }
    if (mp[1]) {
        e.n = pbr_mk_rgba(mp[1], mw[1], mh[1]);
        o->got[1] = e.n != NULL;
    }
    if (mp[3]) {
        e.e = pbr_mk_rgba(mp[3], mw[3], mh[3]);
        o->got[3] = e.e != NULL;
    }
    if (mp[2] || mp[4]) {                   /* rough / metallic share one picture: the size of the first of them */
        int base = mp[2] ? 2 : 4;
        uint32_t w = mw[base], h = mh[base], x, y;
        uint32_t *px = (uint32_t *)malloc((size_t)w * h * 4);
        if (px) {
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++) {
                    uint32_t g = mp[2] ? 255u - pbr_red(mp[2], mw[2], mh[2], x, y, w, h) : 128u;
                    uint32_t m = mp[4] ? pbr_red(mp[4], mw[4], mh[4], x, y, w, h) : 0u;
                    /* V4 stores metal / roughness / height in _m, AO in _r. */
                    if (e.hash==MOSIN_V4 && mp[4] && mp[2] && mw[4]==w && mh[4]==h) {
                        uint32_t src=mp[4][y*w+x];
                        px[y*w+x]=((255u-g)<<24) | ((255u-((src>>8)&255u))<<16) | (m<<8) | (src&255u);
                    } else px[y * w + x] = 0xFF000000u | (g << 16) | (m << 8);
                }
            e.m = pbr_mk_rgba(px, w, h);
            e.rough = mp[2] != NULL;
            e.metal = mp[4] != NULL;
            if (e.m) { o->got[2] = mp[2] != NULL; o->got[4] = mp[4] != NULL; }
            free(px);
        }
    }
    for (k = 0; k < 5; k++)
        free(mp[k]);
    o->e = e;
}

static DWORD WINAPI pbr_build_thread(LPVOID arg)
{
    LONG i;
    (void)arg;
    while ((i = InterlockedIncrement(&s_pb_next) - 1) < s_pb_na)
        pbr_build((int)i);
    return 0;
}

static void pbr_build_all(void)
{
    HANDLE th[7];
    SYSTEM_INFO si;
    MEMORYSTATUSEX ms;
    int n = 0, want, i;
    GetSystemInfo(&si);
    want = (int)si.dwNumberOfProcessors - 2;            /* the picture preload runs at the same time, below normal priority */
    ms.dwLength = sizeof ms;                            /* a texture's maps take up to 100 MB while they are made: fewer at once on 8 GB */
    if (want > 5) want = 5;
    if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys <= (9ull << 30) && want > 1) want = 1;
    if (want > s_pb_na - 1) want = s_pb_na - 1;
    s_pb_next = 0;
    for (i = 0; i < want; i++)
        if ((th[n] = CreateThread(NULL, 0, pbr_build_thread, NULL, 0, NULL)) != NULL)
            n++;
    pbr_build_thread(NULL);
    if (n)
        WaitForMultipleObjects((DWORD)n, th, TRUE, INFINITE);
    for (i = 0; i < n; i++)
        CloseHandle(th[i]);
}

static void pbr_load(void)
{
    int na = 0, k, i, j;
    ULONGLONG t0 = GetTickCount64();
    s_pbr_n = 0;
    memset(s_pbr_tab, 0, sizeof s_pbr_tab);
    for (k = 0; k < 5; k++) {
        s_pb_cnt[k] = pbrmap_scan(k, s_pb_hs[k], PBR_MAX);
        s_pbr_cnt[k] = 0;
        for (i = 0; i < s_pb_cnt[k]; i++) {
            for (j = 0; j < na; j++)
                if (s_pb_all[j] == s_pb_hs[k][i])
                    break;
            if (j == na && na < PBR_MAX)
                s_pb_all[na++] = s_pb_hs[k][i];
        }
    }
    s_pb_na = na;
    s_pb_out = na ? (PbrBuilt *)calloc((size_t)na, sizeof *s_pb_out) : NULL;
    if (s_pb_out)
        pbr_build_all();
    else
        na = 0;
    for (i = 0; i < na && s_pbr_n < PBR_MAX; i++) {
        PbrEnt e = s_pb_out[i].e;
        for (k = 0; k < 5; k++)
            s_pbr_cnt[k] += s_pb_out[i].got[k];
        if (e.n || e.e)
            s_pbr_need = 1;
        if (e.h || e.m || e.n || e.e) {
            s_pbr[s_pbr_n] = e;
            pbr_insert(e.hash, s_pbr_n);
            s_pbr_n++;
        }
    }
    free(s_pb_out);
    s_pb_out = NULL;
    /* grass wind: a flat normal map whose alpha (the bend weight) grows from the root to the tip */
    for (i = 0; i < GRASS_WIND_N && s_pbr_n < PBR_MAX; i++) {
        static uint32_t flat[256 * 256];
        PbrEnt e;
        int x, y;
        if (pbr_find1(k_grass_wind[i]))
            continue;
        for (y = 0; y < 256; y++) {
            float w = (0.88f - (y + 0.5f) / 256.0f) / 0.6f;
            uint32_t a = (uint32_t)((w < 0.0f ? 0.0f : w > 1.0f ? 1.0f : w) * 255.0f);
            for (x = 0; x < 256; x++)
                flat[y * 256 + x] = (a << 24) | 0x8080FFu;
        }
        memset(&e, 0, sizeof e);
        e.hash = k_grass_wind[i];
        e.n = pbr_mk_rgba(flat, 256, 256);
        if (e.n) {
            s_pbr[s_pbr_n] = e;
            pbr_insert(e.hash, s_pbr_n);
            s_pbr_n++;
            s_pbr_need = 1;
        }
    }
    InterlockedExchange(&s_pbr_done, 1);
    fprintf(stderr, "[PBR] %d texture(s) with material maps: height %d, normal %d, rough %d, emissive %d, metallic %d (<hash>_h/_n/_r/_e/_m in mods\\textures), read in %u ms\n",
            s_pbr_n, s_pbr_cnt[0], s_pbr_cnt[1], s_pbr_cnt[2], s_pbr_cnt[3], s_pbr_cnt[4], (unsigned)(GetTickCount64() - t0));
    fflush(stderr);
}

static PbrEnt *pbr_find1(uint64_t hash)
{
    uint32_t k;
    if (!hash)
        return NULL;
    k = (uint32_t)((hash * 0x9E3779B97F4A7C15ull) >> 53) & (PBR_TAB - 1);
    while (s_pbr_tab[k]) {
        PbrEnt *e = &s_pbr[s_pbr_tab[k] - 1];
        if (e->hash == hash)
            return e;
        k = (k + 1) & (PBR_TAB - 1);
    }
    return NULL;
}

static PbrEnt *pbr_get(uint64_t h1, uint64_t h2)
{
    PbrEnt *e;
    if (s_pbr_n < 0)
        pbr_load();
    if (s_pbr_n == 0)
        return NULL;
    e = pbr_find1(h1);
    return e ? e : pbr_find1(h2);
}
int nv2a_gpu_pbr_need(void) { if (s_pbr_n < 0 && s_dev) pbr_load(); return s_pbr_need; }   /* the executor asks before it marks draws */

typedef struct { float v[4]; } VSConsts;

/* Vertex programs on the GPU (nv2a_gpu_draw_program): the title's NV2A
 * program interpreted per vertex, instruction for instruction as
 * nv2a_vsh_run does it, from the raw 128-bit words. Its inputs are the
 * vertex's fetched attributes in a structured buffer, indexed by
 * SV_VertexID; the near-plane clipping the executor did on the CPU is the
 * two clip distances. */
static const char k_hlsl_prog[] =
"cbuffer VSC : register(b0) { float4 vsc; };\n"
"#ifndef NINS\n"
"cbuffer VPROG : register(b2) { uint4 prog[136]; };\n"
"#endif\n"          /* NINS: one program's own shader (vsp_source), its words are constants in front of this text */
"cbuffer VCONST : register(b3) { float4 cst[192]; };\n"
"cbuffer VDRAW : register(b4) {\n"
"  uint4 di;      // x instructions, y inputs per vertex, z first input, w near plane on\n"
"  float4 df;     // x, y anti-aliasing scale, z near-plane offset\n"
"  float4 fogp;   // x, y fog params, z fog on, w fog mode (bits)\n"
"  uint4 slot[4]; // input register -> its place among a vertex's inputs\n"
"  float4 hud;    // x: ultrawide HUD batch shift (fraction of the picture width)\n"
"};\n"
"StructuredBuffer<float4> vin : register(t0);\n"
"struct VOP { float4 pos:SV_Position; noperspective float4 d0:COLOR0;\n"
"  noperspective float4 d1:COLOR1; noperspective float4 fog:TEXCOORD4;\n"
"  float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2;\n"
"  float4 t3:TEXCOORD3; float2 cd:SV_ClipDistance0; };\n"
"uint F(uint w, uint lo, uint n) { return (w >> lo) & ((1u << n) - 1u); }\n"
"float4 swz(float4 v, uint s) {\n"
"  return float4(v[(s >> 6) & 3], v[(s >> 4) & 3], v[(s >> 2) & 3], v[s & 3]);\n"
"}\n"
"void wm(inout float4 d, float4 s, uint m) {\n"
"  if (m & 8) d.x = s.x; if (m & 4) d.y = s.y; if (m & 2) d.z = s.z; if (m & 1) d.w = s.w;\n"
"}\n"
"bool finite1(float x) { return (asuint(x) & 0x7f800000u) != 0x7f800000u; }\n"
"VOP vsprog(uint vid : SV_VertexID) {\n"
"  float4 r[13], o[13];\n"
"  int a0 = 0;\n"
"  uint vb = di.z + vid * di.y, k, s;\n"
"  [unroll] for (k = 0; k < 13; k++) { r[k] = 0; o[k] = 0; }\n"
"  o[3].w = 1; o[4].w = 1; o[9].w = 1; o[10].w = 1; o[11].w = 1; o[12].w = 1;\n"
"#ifdef NINS\n"
"  [unroll(NINS)] for (s = 0; s < NINS; s++) {\n"
"#else\n"
"  [loop] for (s = 0; s < di.x; s++) {\n"
"#endif\n"
"    uint4 ins = prog[s];\n"
"    float4 src[3];\n"
"    [unroll] for (k = 0; k < 3; k++) {\n"
"      uint neg, sw, mux, reg;\n"
"      if (k == 0) { neg = F(ins.y, 8, 1); sw = F(ins.y, 0, 8); mux = F(ins.z, 26, 2); reg = F(ins.z, 28, 4); }\n"
"      else if (k == 1) { neg = F(ins.z, 25, 1); sw = F(ins.z, 17, 8); mux = F(ins.z, 11, 2); reg = F(ins.z, 13, 4); }\n"
"      else { neg = F(ins.z, 10, 1); sw = F(ins.z, 2, 8); mux = F(ins.w, 28, 2); reg = (F(ins.z, 0, 2) << 2) | F(ins.w, 30, 2); }\n"
"      float4 v;\n"
"      if (mux == 1) v = reg <= 12 ? r[reg] : r[0];\n"
"      else if (mux == 2) { uint ir = F(ins.y, 9, 4); v = vin[vb + slot[ir >> 2][ir & 3]]; }\n"
"      else {\n"
"        int ci = (int)F(ins.y, 13, 8) + (F(ins.w, 1, 1) ? a0 : 0);\n"
"        v = (ci < 0 || ci >= 192) ? float4(0, 0, 0, 0) : cst[ci];\n"
"      }\n"
"      v = swz(v, sw);\n"
"      src[k] = neg ? -v : v;\n"
"    }\n"
"    float4 A = src[0], B = src[1], C = src[2];\n"
"    uint mac = F(ins.y, 21, 4), ilu = F(ins.y, 25, 3);\n"
"    float4 m = 0, il = 0;\n"
"    if (mac != 0) {\n"
"      m = A;\n"
"      if (mac == 2) m = A * B;\n"
"      else if (mac == 3) m = A + C;\n"
"      else if (mac == 4) m = A * B + C;\n"
"      else if (mac == 5) m = (A.x * B.x + A.y * B.y + A.z * B.z).xxxx;\n"
"      else if (mac == 6) m = (A.x * B.x + A.y * B.y + A.z * B.z + B.w).xxxx;\n"
"      else if (mac == 7) m = (A.x * B.x + A.y * B.y + A.z * B.z + A.w * B.w).xxxx;\n"
"      else if (mac == 8) m = float4(1, A.y * B.y, A.z, B.w);\n"
"      else if (mac == 9) m = A < B ? A : B;\n"
"      else if (mac == 10) m = A >= B ? A : B;\n"
"      else if (mac == 11) m = A < B ? 1.0 : 0.0;\n"
"      else if (mac == 12) m = A >= B ? 1.0 : 0.0;\n"
"      else if (mac == 13) a0 = (int)floor(A.x + 0.001);\n"
"    }\n"
"    if (ilu != 0) {\n"
"#ifdef NINS\n"
"      if (ilu != 1) C = asfloat(asuint(C) ^ (di.w >> 31));\n"   /* di.w is 0..3: nothing changes, but the compiler can no longer turn
                                                                       1 / (1 / sqrt(x)) into sqrt(x), which differs in the last bit */
"#endif\n"
"      float x = C.x;\n"
"      il = C;\n"
"      if (ilu == 2) il = (x == 0 ? asfloat(0x7f800000u) : 1.0 / x).xxxx;\n"
"      else if (ilu == 3) {\n"
"        float f = 1.0 / x;\n"
"        if (abs(f) < 5.42101e-20) f = f < 0 ? -5.42101e-20 : 5.42101e-20;\n"
"        if (abs(f) > 1.884467e19) f = f < 0 ? -1.884467e19 : 1.884467e19;\n"
"        il = f.xxxx;\n"
"      }\n"
"      else if (ilu == 4) il = (1.0 / sqrt(abs(x))).xxxx;\n"
"      else if (ilu == 5) { float fl = floor(x); il = float4(exp2(fl), x - fl, exp2(x), 1); }\n"
"      else if (ilu == 6) {\n"
"        float ax = abs(x);\n"
"        if (ax == 0) il = float4(asfloat(0xff800000u), 1, asfloat(0xff800000u), 1);\n"
"        else { float e = floor(log2(ax)); il = float4(e, ax / exp2(e), log2(ax), 1); }\n"
"      }\n"
"      else if (ilu == 7) {\n"
"        float nl = C.x > 0 ? C.x : 0, nh = C.y > 0 ? C.y : 0;\n"
"        float p = clamp(C.w, -127.9961, 127.9961);\n"
"        il = float4(1, nl, C.x > 0 ? pow(nh, p) : 0, 1);\n"
"      }\n"
"    }\n"
"    uint mm = F(ins.w, 24, 4), im = F(ins.w, 16, 4), td = F(ins.w, 20, 4);\n"
"    if (mac != 0 && mac != 13 && mm != 0 && td <= 12) wm(r[td], m, mm);\n"
"    if (ilu != 0 && im != 0) { uint it = mac != 0 ? 1 : td; if (it <= 12) wm(r[it], il, im); }\n"
"    uint om = F(ins.w, 12, 4);\n"
"    if (om != 0 && F(ins.w, 11, 1) != 0) {\n"
"      float4 so = F(ins.w, 2, 1) ? il : m;\n"
"      uint oa = F(ins.w, 3, 8);\n"
"      if (oa == 0) wm(r[12], so, om); else if (oa < 13) wm(o[oa], so, om);\n"
"    }\n"
"    if (F(ins.w, 0, 1)) break;\n"
"  }\n"
"  float4 P = r[12];\n"
"  if (P.w == 0 && asuint(P.w) == 0 && abs(P.x) < 1e15 && abs(P.y) < 1e15) P.w = 1;\n"
"  else if (abs(P.w) < 5.421011e-20) P.w = (asuint(P.w) >> 31) ? -5.421011e-20 : 5.421011e-20;\n"
"  // ultrawide HUD: df.w = k > 0 squeezes the batch's x by k around the centre, hud.x moves the whole batch (the CPU chose its\n"
"  // edge from where the batch is). Vertices on the very edge (a full-screen quad) stay, so fades and tints still cover it all\n"
"  if (df.w > 0 && P.x > 0.5 && P.x < 639.5) P.x = (0.5 + (P.x / 640.0 - 0.5) * df.w + hud.x) * 640.0;\n"
"  if (df.w < 0 && hud.z > 0 && hud.w == 0) P.x = (P.x + hud.y) * 0.5;\n"
"  if (df.w < 0 && (hud.w == 0 || abs(P.y-hud.x)<119.5)) P.y = hud.x + (P.y - hud.x) * (-df.w);\n"
"  // co-op split HUD: hud.y > 0 squeezes y into one player's half (hud.z = where the half starts), full-screen quads included\n"
"  if (df.w >= 0 && hud.y > 0) P.y = (hud.z + P.y / 480.0 * hud.y) * 480.0;\n"
"  P.x *= df.x; P.y *= df.y;\n"
"  VOP v;\n"
"  float w = P.w;\n"
"  v.cd = (di.w & 2) ? float2(1, 1) : float2(w - 1e-3, (di.w & 1) ? P.z * w - df.z * w : 1.0);\n"
"  v.pos = float4((P.x * vsc.x * 2.0 - 1.0) * w, (1.0 - P.y * vsc.y * 2.0) * w, P.z * vsc.z * w, w);\n"
"  if (!finite1(P.x) || !finite1(P.y) || !finite1(P.z) || !finite1(P.w)\n"
"      || !finite1(v.cd.x) || !finite1(v.cd.y))\n"
"    v.pos = asfloat(0x7fc00000u).xxxx;   // dropped, as the software clipper drops it\n"
"  v.d0 = saturate(o[3]); v.d1 = saturate(o[4]);\n"
"  {\n"
"    float d = o[5].x, f, px = fogp.x, py = fogp.y;\n"
"    uint mode = asuint(fogp.w);\n"
"    if (fogp.z == 0) f = 1;\n"
"    else {\n"
"      if (mode == 0x800u || mode == 0x802u) f = px + exp2(d * py * 16.0) - 1.5;\n"
"      else if (mode == 0x801u || mode == 0x803u) f = px + exp2(-d * d * py * py * 32.0) - 1.5;\n"
"      else f = px + d * py - 1.0;\n"
"      if (mode == 0x802u || mode == 0x803u || mode == 0x804u) f = abs(f);\n"
"      if (!finite1(f) && (asuint(f) & 0x007fffffu) != 0) f = 1;\n"
"      f = clamp(f, 0, 1);\n"
"    }\n"
"    v.fog = float4(f, 0, 0, 0);\n"
"  }\n"
"  v.t0 = o[9]; v.t1 = o[10]; v.t2 = o[11]; v.t3 = o[12];\n"
"  return v;\n"
"}\n";

static ID3D11VertexShader *s_vs_prog;
/* ---- vertex programs with a shader of their own ----------------------------------------------------------------------------------
 * The shader above decodes the program's words for every vertex: 100 000 vertices cost the card 0.3-0.45 ms a frame. A program that
 * is drawn gets the same shader text with its words as constants and the loop unrolled, so the compiler itself throws the decoding
 * away and what remains is the program (tools_dbg/vs_spec_test.py: the same bits out). Compiled on a thread of its own, kept in
 * shader_cache (fx_cache.h); until it is there, and if it fails, the general shader draws. RECOMP_VS_SPEC=0 turns it off. */
#define VSP_MAX 96
typedef struct {
    uint64_t hash;
    uint32_t n, w[136][4];
    ID3D11VertexShader *vs;
    volatile LONG state;                /* 1 waits for its shader, 2 has it, 3 failed */
    uint32_t clo, chi;                  /* the constants it can read: clo .. chi - 1 */
    uint32_t seen;                      /* the frame its shader was first noticed: used from the next one, never in the middle of one */
} VsSpec;
static VsSpec *s_vsp[VSP_MAX];
static volatile LONG s_vsp_n;
static HANDLE s_vsp_event;
static VsSpec *s_vsp_cur;               /* of the program loaded last (s_vsp_ver, _nins, _ptr) */
static uint32_t s_vsp_ver = 0xFFFFFFFFu, s_vsp_nins;
static const void *s_vsp_ptr;
static ID3D11VertexShader *s_vsp_bound; /* the vertex shader the program pipeline has bound */

static char *vsp_source(const uint32_t (*w)[4], uint32_t n)
{
    size_t cap = sizeof k_hlsl_prog + 256 + (size_t)n * 64, k;
    char *t = (char *)malloc(cap);
    uint32_t i;
    if (!t)
        return NULL;
    k = (size_t)snprintf(t, cap, "#define NINS %u\nstatic const uint4 prog[NINS] = {\n", n);
    for (i = 0; i < n; i++)
        k += (size_t)snprintf(t + k, cap - k, "uint4(0x%08Xu, 0x%08Xu, 0x%08Xu, 0x%08Xu)%s\n", w[i][0], w[i][1], w[i][2], w[i][3], i + 1 < n ? "," : "");
    snprintf(t + k, cap - k, "};\n%s", k_hlsl_prog);
    return t;
}
/* RECOMP_GPU_VS_CHECK: the program's outputs streamed out (a geometry shader
 * made from the vertex shader itself) so the executor can compare them with
 * nv2a_vsh_run's. 34 floats a vertex: pos, d0, d1, fog, t0..t3, clip. */
static ID3D11GeometryShader *s_so_gs;
static ID3D11Buffer *s_so_buf, *s_so_stage;
static float *s_cap_out;
#define SO_FLOATS 34
#define SO_MAX_VERTS 65536
static ID3D11Buffer *s_cb_prog, *s_cb_const, *s_cb_draw, *s_vin;
static ID3D11ShaderResourceView *s_vin_srv;
static UINT s_vin_pos;                  /* bytes, a ring like s_vb */
#define GPU_VIN_BYTES (16u << 20)
/* THE GEOMETRY MEMORY's part on the card (nv2a_geo.inc, 2026-12-23): the vertices and triangles of batches that come back unchanged, in the
 * card's own memory; such a draw sends nothing. When a buffer is full everything in it is given up at once (s_geo_gen) and comes back as it is
 * drawn; what a draw already queued reads is safe, the driver keeps the copies and draws in order. */
#define GEO_VB_BYTES (96u << 20)
#define GEO_IB_BYTES (24u << 20)
#define GEO_FRAME_BYTES (2u << 20)       /* sent at most in one picture; the rest is drawn the ordinary way until its turn */
static ID3D11Buffer *s_geo_vb, *s_geo_ib;
static ID3D11ShaderResourceView *s_geo_srv;
static UINT s_geo_vpos, s_geo_ipos, s_geo_sent;
static uint32_t s_geo_gen = 1, s_geo_sent_frame;
static int s_geo_state;                  /* 0 not made, 1 ready, -1 no */
static Nv2aGpuGeo *s_geo;
static uint32_t s_prog_loaded_ver = 0xFFFFFFFFu, s_prog_loaded_n;
static const void *s_prog_loaded_ptr;
static uint32_t s_const_loaded_ver = 0xFFFFFFFFu, s_const_loaded_lo, s_const_loaded_hi;    /* which constants of that version are on the card */
typedef struct {
    uint32_t di[4];
    float df[4];
    float fogp[4];
    uint32_t slot[16];
    float hud[4];                       /* x: ultrawide HUD batch shift (fraction of the picture width) */
} VDrawConsts;

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr;
    /* the generic shader (and the vertex shader) are compiled at start-up, on the game's thread: no weapon lighting in it (that code
     * makes this compile several seconds longer); the weapon's own variants have it (pss_source) */
    hr = fxc_compile(k_hlsl, sizeof k_hlsl - 1, "nv2a_gpu", NULL, NULL,
                    entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] %s: shader compile failed (0x%08lX)\n%s\n",
                entry, (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static int gpu_init(void)
{
    static const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got;
    UINT flags = getenv("RECOMP_GPU_DEBUG") ? D3D11_CREATE_DEVICE_DEBUG : 0;
    ID3DBlob *vs, *ps;
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, levels,
                           2, D3D11_SDK_VERSION, &s_dev, &got, &s_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags,
                               levels + 1, 1, D3D11_SDK_VERSION, &s_dev, &got,
                               &s_ctx);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] no D3D11 device (0x%08lX): software"
                        " rasteriser\n", (unsigned long)hr);
        return 0;
    }
    if (FAILED(ID3D11DeviceContext_QueryInterface(s_ctx, &IID_ID3D11DeviceContext1,
                                                  (void **)&s_ctx1)))
        s_ctx1 = NULL;
    scale_init();

    vs = compile("vsmain", "vs_5_0");
    ps = compile("psmain", "ps_5_0");
    if (!vs || !ps)
        return 0;
    ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(vs),
                                    ID3D10Blob_GetBufferSize(vs), NULL, &s_vs);
    ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(ps),
                                   ID3D10Blob_GetBufferSize(ps), NULL, &s_ps);
    {
        static const D3D11_INPUT_ELEMENT_DESC el[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,   D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "COLOR",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 64,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 80,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 96,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 112, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        ID3D11Device_CreateInputLayout(s_dev, el, 8,
                                       ID3D10Blob_GetBufferPointer(vs),
                                       ID3D10Blob_GetBufferSize(vs), &s_il);
    }
    ID3D10Blob_Release(vs);
    ID3D10Blob_Release(ps);
    {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.ByteWidth = GPU_VB_BYTES;
        ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_vb);
        s_vb_bytes = GPU_VB_BYTES;
        bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        bd.ByteWidth = GPU_IB_BYTES;
        ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_ib);
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.ByteWidth = sizeof(VSConsts);
        ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_cb_vs);
        bd.ByteWidth = (sizeof(PSConsts) + 15) & ~15u;
        ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_cb_ps);
    }
    {
        /* No culling (the software path draws both windings), no depth
         * clipping (the executor clips at the near plane itself and the
         * software path never clipped far), the clip rectangle as scissor. */
        D3D11_RASTERIZER_DESC rd;
        memset(&rd, 0, sizeof rd);
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        rd.ScissorEnable = TRUE;
        ID3D11Device_CreateRasterizerState(s_dev, &rd, &s_rs);
    }
    if (!s_vs || !s_ps || !s_il || !s_vb || !s_cb_vs || !s_cb_ps || !s_rs)
        return 0;
    fprintf(stderr, "[NV2A-GPU] D3D11 device ready (feature level %X)%s\n",
            (unsigned)got, s_ctx1 ? "" : ", no ClearView");
    return 1;
}

static ID3DBlob *compile_src(const char *src, size_t n, const char *entry,
                            const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = fxc_compile(src, n, "nv2a_prog", NULL, NULL, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] %s: shader compile failed (0x%08lX)%s%s" "\n",
                entry, (unsigned long)hr, err ? "\n" : "",
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

/* both kinds of vertex program shader: strict floating point, or the compiler and the driver would join a multiply and an add in one of
 * them and not in the other, and the same vertex would land a hair beside itself */
static ID3DBlob *vsp_compile(const char *src, size_t n)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = fxc_compile(src, n, "nv2a_prog", NULL, NULL, "vsprog", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] vertex program shader failed (0x%08lX) %s\n", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        code = NULL;
    }
    if (err)
        ID3D10Blob_Release(err);
    return code;
}

static DWORD WINAPI vsp_worker(LPVOID unused)
{
    LONG done = 0;
    (void)unused;
    for (;;) {
        WaitForSingleObject(s_vsp_event, INFINITE);
        while (done < s_vsp_n) {
            VsSpec *e = s_vsp[done++];
            DWORD t0 = GetTickCount();
            char *src = vsp_source((const uint32_t (*)[4])e->w, e->n);
            ID3DBlob *b = src ? vsp_compile(src, strlen(src)) : NULL;
            ID3D11VertexShader *vs = NULL;
            free(src);
            if (b) {
                if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs)))
                    vs = NULL;
                ID3D10Blob_Release(b);
            }
            e->vs = vs;
            fprintf(stderr, "[VSPEC] program %016llx, %u instructions: %s in %lu ms\n", (unsigned long long)e->hash, e->n,
                    vs ? "its own shader is ready" : "FAILED (the general shader stays)", (unsigned long)(GetTickCount() - t0));
            InterlockedExchange(&e->state, vs ? 2 : 3);
        }
    }
}

/* Which constants a program can read (the shader's own rule for a source that is neither a register nor an input), so a draw copies those
 * to the card and not all 192 (3 KB): a relative address can reach any of them. */
static void vsp_consts(const uint32_t (*w)[4], uint32_t n, uint32_t *lo, uint32_t *hi)
{
    uint32_t i, a = 192, b = 0;
    for (i = 0; i < n; i++) {
        uint32_t mux[3], k, c = (w[i][1] >> 13) & 255u;
        mux[0] = (w[i][2] >> 26) & 3u;
        mux[1] = (w[i][2] >> 11) & 3u;
        mux[2] = (w[i][3] >> 28) & 3u;
        for (k = 0; k < 3; k++) {
            if (mux[k] == 1 || mux[k] == 2)
                continue;
            if ((w[i][3] >> 1) & 1u) {
                *lo = 0;
                *hi = 192;
                return;
            }
            if (c < 192) {
                if (c < a) a = c;
                if (c + 1 > b) b = c + 1;
            }
        }
    }
    *lo = a < b ? a : 0;
    *hi = a < b ? b : 1;
}

/* the program's own entry, made (and its shader asked for) the first time it is drawn; NULL = none for it */
static VsSpec *vsp_find(const uint32_t (*w)[4], uint32_t n)
{
    static int on = -1;
    uint64_t h = 14695981039346656037ull;
    uint32_t i;
    VsSpec *e;
    if (on < 0) {
        const char *v = getenv("RECOMP_VS_SPEC");
        on = !(v && v[0] == '0') && !getenv("RECOMP_GPU_VS_CHECK");
        if (on) {
            HANDLE t;
            s_vsp_event = CreateEventA(NULL, FALSE, FALSE, NULL);
            t = s_vsp_event ? CreateThread(NULL, 0, vsp_worker, NULL, 0, NULL) : NULL;
            if (!t)
                on = 0;
            else {
                SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
                CloseHandle(t);
            }
        }
    }
    if (!on || !n || n > 136)
        return NULL;
    for (i = 0; i < n; i++) {
        h = (h ^ (((uint64_t)w[i][1] << 32) | w[i][0])) * 1099511628211ull;
        h = (h ^ (((uint64_t)w[i][3] << 32) | w[i][2])) * 1099511628211ull;
        h ^= h >> 31;
    }
    for (i = 0; i < (uint32_t)s_vsp_n; i++)
        if (s_vsp[i]->hash == h && s_vsp[i]->n == n && !memcmp(s_vsp[i]->w, w, (size_t)n * 16))
            return s_vsp[i];
    if (s_vsp_n >= VSP_MAX || !(e = (VsSpec *)calloc(1, sizeof *e)))
        return NULL;
    e->hash = h;
    e->n = n;
    memcpy(e->w, w, (size_t)n * 16);
    vsp_consts(w, n, &e->clo, &e->chi);
    e->state = 1;
    s_vsp[s_vsp_n] = e;
    InterlockedIncrement(&s_vsp_n);
    SetEvent(s_vsp_event);
    return e;
}

/* The program path's shader and buffers, made on first use. 0 when the
 * device cannot (no NO_OVERWRITE maps on a buffer a shader reads, which
 * the input ring needs), and the executor keeps running programs itself. */
static int prog_init(void)
{
    static int state = -1;
    D3D11_FEATURE_DATA_D3D11_OPTIONS op;
    D3D11_BUFFER_DESC bd;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    ID3DBlob *b;

    if (state >= 0)
        return state;
    state = 0;
    memset(&op, 0, sizeof op);
    if (FAILED(ID3D11Device_CheckFeatureSupport(s_dev, D3D11_FEATURE_D3D11_OPTIONS,
                                                &op, sizeof op))
        || !op.MapNoOverwriteOnDynamicBufferSRV) {
        fprintf(stderr, "[NV2A-GPU] vertex programs stay on the CPU (no"
                        " NO_OVERWRITE on shader-read buffers)" "\n");
        return 0;
    }
    if (!(b = vsp_compile(k_hlsl_prog, sizeof k_hlsl_prog - 1)))
        return 0;
    if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                               ID3D10Blob_GetBufferSize(b), NULL,
                                               &s_vs_prog))) {
        ID3D10Blob_Release(b);
        return 0;
    }
    if (getenv("RECOMP_GPU_VS_CHECK")) {
        static const D3D11_SO_DECLARATION_ENTRY so[] = {
            { 0, "SV_POSITION", 0, 0, 4, 0 }, { 0, "COLOR", 0, 0, 4, 0 },
            { 0, "COLOR", 1, 0, 4, 0 }, { 0, "TEXCOORD", 4, 0, 4, 0 },
            { 0, "TEXCOORD", 0, 0, 4, 0 }, { 0, "TEXCOORD", 1, 0, 4, 0 },
            { 0, "TEXCOORD", 2, 0, 4, 0 }, { 0, "TEXCOORD", 3, 0, 4, 0 },
            { 0, "SV_ClipDistance", 0, 0, 2, 0 } };
        UINT stride = SO_FLOATS * 4;
        D3D11_BUFFER_DESC sb;
        HRESULT hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(
            s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b),
            so, 9, &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, NULL, &s_so_gs);
        memset(&sb, 0, sizeof sb);
        sb.ByteWidth = SO_MAX_VERTS * SO_FLOATS * 4;
        sb.Usage = D3D11_USAGE_DEFAULT;
        sb.BindFlags = D3D11_BIND_STREAM_OUTPUT;
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateBuffer(s_dev, &sb, NULL, &s_so_buf);
        sb.Usage = D3D11_USAGE_STAGING;
        sb.BindFlags = 0;
        sb.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateBuffer(s_dev, &sb, NULL, &s_so_stage);
        fprintf(stderr, "[NV2A-GPU] vertex program check %s (0x%08lX)\n",
                SUCCEEDED(hr) ? "on" : "unavailable", (unsigned long)hr);
        if (FAILED(hr))
            s_so_gs = NULL;
    }
    ID3D10Blob_Release(b);
    memset(&bd, 0, sizeof bd);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = 136 * 16;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_cb_prog)))
        return 0;
    bd.ByteWidth = 192 * 16;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_cb_const)))
        return 0;
    bd.ByteWidth = sizeof(VDrawConsts);
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_cb_draw)))
        return 0;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = 16;
    bd.ByteWidth = GPU_VIN_BYTES;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_vin)))
        return 0;
    memset(&sv, 0, sizeof sv);
    sv.Format = DXGI_FORMAT_UNKNOWN;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.FirstElement = 0;
    sv.Buffer.NumElements = GPU_VIN_BYTES / 16;
    if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_vin,
                                                     &sv, &s_vin_srv)))
        return 0;
    fprintf(stderr, "[NV2A-GPU] vertex programs run on the GPU"
                    " (RECOMP_GPU_VS=0 keeps them on the CPU)" "\n");
    state = 1;
    return 1;
}

int nv2a_gpu_program_ok(void)
{
    return s_on > 0 && prog_init();
}

void nv2a_gpu_geo(Nv2aGpuGeo *g) { s_geo = g; }

/* 1 = this kept batch is in the card's memory (put there now if there was room this picture) */
static int geo_place(Nv2aGpuGeo *g)
{
    static uint32_t *tmp, tmp_n;
    const UINT unit = g->nused * 16u, vb = g->nv * unit, ib = g->ngi * 4u;
    D3D11_BOX bx;
    UINT at;
    uint32_t k;
    if (g->gen == s_geo_gen)
        return 1;
    if (g->uses < 2u || s_geo_state < 0 || !vb || (!ib && g->gi))
        return 0;                                       /* (no triangles at all: only the vertices are kept, the severed limbs) */
    if (!s_geo_state) {
        D3D11_BUFFER_DESC bd;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv;
        const char *e = getenv("RECOMP_GEO_GPU");
        s_geo_state = -1;
        if (e && e[0] == '0')
            return 0;
        memset(&bd, 0, sizeof bd);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = 16;
        bd.ByteWidth = GEO_VB_BYTES;
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_geo_vb)))
            return 0;
        memset(&sv, 0, sizeof sv);
        sv.Format = DXGI_FORMAT_UNKNOWN;
        sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sv.Buffer.NumElements = GEO_VB_BYTES / 16u;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_geo_vb, &sv, &s_geo_srv)))
            return 0;
        bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
        bd.MiscFlags = 0;
        bd.StructureByteStride = 0;
        bd.ByteWidth = GEO_IB_BYTES;
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_geo_ib)))
            return 0;
        s_geo_state = 1;
        fprintf(stderr, "[GEO] the card keeps up to %u MB of vertices and %u MB of triangles\n", GEO_VB_BYTES >> 20, GEO_IB_BYTES >> 20);
    }
    if (s_geo_sent_frame != s_frame) {
        s_geo_sent_frame = s_frame;
        s_geo_sent = 0;
    }
    if (vb + ib > GEO_FRAME_BYTES * 4u || (s_geo_sent && s_geo_sent + vb + ib > GEO_FRAME_BYTES))
        return 0;
    if (tmp_n < g->ngi) {
        uint32_t *q = (uint32_t *)realloc(tmp, (size_t)g->ngi * 4);
        if (!q)
            return 0;
        tmp = q;
        tmp_n = g->ngi;
    }
    at = (s_geo_vpos + unit - 1u) / unit * unit;
    if (at + vb > GEO_VB_BYTES || s_geo_ipos + ib > GEO_IB_BYTES) {
        s_geo_gen++;
        at = 0;
        s_geo_ipos = 0;
        fprintf(stderr, "[GEO] the card's part is full: begun again (time %u)\n", s_geo_gen - 1u);
    }
    g->vbase = at / unit;
    g->ibase = s_geo_ipos / 4u;
    for (k = 0; k < g->ngi; k++)
        tmp[k] = g->gi[k] + g->vbase;
    memset(&bx, 0, sizeof bx);
    bx.bottom = bx.back = 1;
    bx.left = at;
    bx.right = at + vb;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_geo_vb, 0, &bx, g->vin, 0, 0);
    if (ib) {
        bx.left = s_geo_ipos;
        bx.right = s_geo_ipos + ib;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_geo_ib, 0, &bx, tmp, 0, 0);
    }
    s_geo_vpos = at + vb;
    s_geo_ipos += ib;
    s_geo_sent += vb + ib;
    g->gen = s_geo_gen;
    return 1;
}

/* ---- Ultrawide (RECOMP_ASPECT) -------------------------------------------
 * The title's widescreen mode draws 16:9 squeezed into the 640x480 frame. For a wider screen the game side (recomp_manual.c)
 * widens the world's horizontal view and tells the presenters the shape of the gameplay picture it is drawing
 * (recomp_wide_frame); menus, the pause screen and anything else stay 16:9. RECOMP_ASPECT = "21:9", "2.37", or "auto"
 * (the window's shape, from what the presenters report; before the first frame the monitor's). Shapes at or under 16:9 mean
 * off (a taller window never narrows the view); the widest is 32:9. */
volatile LONG g_netplay_view;
volatile LONG g_online_return;

/* Read from the guest attributes, never from write-combined GPU memory.
 * Classify the actual four corners, independent of vertex order. The
 * guest uses both strips and triangle lists, with or without dividers.
 * A full scissor alone does not imply a full-screen effect. */
static int online_rect(long view,const float (*src)[4],unsigned count,
                       unsigned stride,unsigned attr,int normalized)
{
    if ((count!=4 && count!=6) || (view!=1 && view!=2 && (view<5 || view>8))) return 0;
    float l=640,r=0,t=480,b=0;
    for (unsigned i=0;i<count;i++) {
        const float *p=src[i*stride+attr];
        float x=p[0]*(normalized ? 640.f : 1.f), y=p[1]*(normalized ? 480.f : 1.f);
        if (!(x>=0 && x<=640 && y>=0 && y<=480)) return 0;
        if (x<l) l=x;
        if (x>r) r=x;
        if (y<t) t=y;
        if (y>b) b=y;
    }
    /* A 241/480 normalized coordinate can round to 240.99998. */
    int bottom=fabsf(t-240)<.001f || fabsf(t-241)<.001f;
    int right=fabsf(l-320)<.001f || fabsf(l-321)<.001f;
    if (!(bottom ? b==480 : t==0 && (fabsf(b-239)<.001f || fabsf(b-240)<.001f))) return 0;
    if (view>=5) {
        if (!(right ? r==640 : l==0 && (fabsf(r-319)<.001f || fabsf(r-320)<.001f))) return 0;
    } else if (l!=0 || r!=640) return 0;
    unsigned corners=0;
    for (unsigned i=0;i<count;i++) {
        const float *p=src[i*stride+attr];
        float x=p[0]*(normalized ? 640.f : 1.f), y=p[1]*(normalized ? 480.f : 1.f);
        if ((x!=l && x!=r) || (y!=t && y!=b)) return 0;
        corners|=1u<<((x==r)+2*(y==b));
    }
    return corners==15 ? (view>=5 ? 5+right+2*bottom : 1+bottom) : 0;
}

static void expand_online_rect(long view,const float (*src)[4],float (*dst)[4],
                               unsigned count,unsigned stride,unsigned attr,int normalized)
{
    if (!view || online_rect(view,src,count,stride,attr,normalized)!=view) return;
    float w=normalized ? 1.f : 640.f, h=normalized ? 1.f : 480.f;
    float midx=(view<=2 ? .5f : view==6 || view==8 ? .75f : .25f)*w;
    float midy=(view==2 || view>=7 ? .75f : .25f)*h;
    for (unsigned i=0;i<count;i++) {
        unsigned n=i*stride+attr;
        dst[n][0]=src[n][0]>midx ? w : 0;
        dst[n][1]=src[n][1]>midy ? h : 0;
    }
}

/* The native 4:3 sight is a single neutral-grey textured quad. In a
 * half view the game crops 480 rows around the 239-row optical centre.
 * In quarters it fits the whole mask into 319x239. Identify the mask
 * independently of input focus and the campaign weapon-name table. */
static int online_scope_quad(const float (*src)[4],float (*dst)[4],
                             unsigned width,unsigned height,float aspect)
{
    if ((width!=640 && width!=319) || height!=239 || !(aspect>=1.f && aspect<=5.f)) return 0;
    float half=width==640 ? 240.f : height*.5f;
    float cy=height*.5f;
    unsigned corners=0, uv=0;
    for (unsigned i=0;i<4;i++) {
        const float *p=src[3*i], *colour=src[3*i+1], *tc=src[3*i+2];
        if ((p[0]!=0 && p[0]!=width) || fabsf(p[1]-cy)!=half) return 0;
        for (unsigned j=0;j<3;j++)
            if (!(fabsf(colour[j]-.5f)<.004f)) return 0;
        for (unsigned j=0;j<2;j++)
            if (!(fabsf(fabsf(tc[j]-.5f)-.5f)<.005f)) return 0;
        corners|=1u<<((p[0]>0)+2*(p[1]>cy));
        uv|=1u<<((tc[0]>.5f)+2*(tc[1]>.5f));
    }
    if (corners!=15 || uv!=15) return 0;
    /* A player viewport is doubled in Y and, in quarters, also X.
     * Preserve the texture orientation. Centre on the final viewport,
     * including the one-pixel offset on the far side of a divider. */
    float radius=120.f*aspect*.75f;
    for (unsigned i=0;i<4;i++)
        dst[3*i][1]=cy+(src[3*i][1]>cy ? radius : -radius);
    return 1;
}

static float s_wide_fixed = -1.0f;                  /* -1 not read, 0 none, > 0 fixed */
static int s_wide_auto;
static volatile float s_client_asp;                 /* the window's client shape, as the presenters last saw it */
static volatile float s_frame_asp;
static volatile DWORD s_frame_tick;
static int (*volatile s_wide_gate)(void);           /* 0 = no wide picture now (a menu is up) */

#define WIDE_MIN_ASPECT 1.80f
#define WIDE_MAX_ASPECT 3.60f

/* 16:10 uses the same projection path as ultrawide. Keep the native
 * widescreen fallback for 4:3 and ordinary 16:9 window sizes. */
static float gameplay_aspect(float a)
{
    if (a > 1.599f && a < 1.601f) return 1.6f;
    return a < WIDE_MIN_ASPECT ? 0.0f : a > WIDE_MAX_ASPECT ? WIDE_MAX_ASPECT : a;
}

static void wide_read(void)
{
    const char *e = getenv("RECOMP_ASPECT");
    float a = 0.0f, w, h;
    s_wide_fixed = 0.0f;
    if (!e || !*e)
        return;
    if (!_stricmp(e, "auto"))
        s_wide_auto = 1;
    else if (sscanf(e, "%f:%f", &w, &h) == 2 && h > 0.0f)
        a = w / h;
    else
        a = (float)atof(e);
    s_wide_fixed = gameplay_aspect(a);
}

/* Zero restores the startup setting, including custom ratios. */
static volatile LONG s_aspect_selection;
void recomp_wide_select(int mode)
{
    InterlockedExchange(&s_aspect_selection,mode);
}

/* The configured gameplay shape: 0 = plain 16:9. */
float recomp_wide_target(void)
{
    float a;
    if (s_wide_fixed < 0.0f)
        wide_read();
    LONG mode=s_aspect_selection;
    if (mode==4) return 1.6f;
    if (mode==2) return 21.f/9.f;
    if (mode==1) return 0.f;
    if (mode!=3 && !s_wide_auto)
        return s_wide_fixed;
    a = s_client_asp;
    if (a <= 0.0f) {
        int mw = GetSystemMetrics(SM_CXSCREEN), mh = GetSystemMetrics(SM_CYSCREEN);
        a = mh > 0 ? (float)mw / (float)mh : 0.0f;
    }
    return gameplay_aspect(a);
}

void recomp_wide_set_gate(int (*gate)(void)) { s_wide_gate = gate; }

/* The game side: the gameplay picture being drawn is this shape (called every view update; 0 = normal). */
void recomp_wide_frame(float asp)
{
    s_frame_asp = asp;
    s_frame_tick = GetTickCount();
}

/* Presenters: the shape to show the frame at (dflt = the shape it has without ultrawide). */
float recomp_present_aspect(float dflt)
{
    float a = s_frame_asp;
    int (*g)(void) = s_wide_gate;
    if (a > 0.0f && GetTickCount() - s_frame_tick < 250u && (!g || g()))
        return a;
    return dflt;
}

/* The factor the 2D HUD is squeezed in x by (the shader also moves each element to its own edge: left ones to the left edge, right
 * ones to the right edge, the middle ones stay in the middle): the game's own 16:9 HUD shape over the picture's shape. 0 = leave the
 * HUD alone (no gameplay picture now, or the picture is not wider than 16:9). */
float recomp_wide_hud_k(void)
{
    float a = recomp_present_aspect(0.0f);
    if (g_netplay_view) return a == 1.6f ? -0.45f : -0.5f;
    if (a == 1.6f) return (16.f / 9.f) / a;
    return a > 16.0f / 9.0f + 0.01f ? (16.0f / 9.0f) / a : 0.0f;
}

/* Presenters report the window's client size (the shape "auto" follows). */
void recomp_wide_client(unsigned cw, unsigned ch)
{
    if (cw && ch)
        s_client_asp = (float)cw / (float)ch;
}

static void scale_init(void)
{
    const char *r = getenv("RECOMP_GPU_RES");
    const char *e = getenv("RECOMP_GPU_SCALE");
    unsigned rw = 0, rh = 0;
    if (r && sscanf(r, "%ux%u", &rw, &rh) == 2 && rw >= 640 && rh >= 480
        && rw <= 640 * 8 && rh <= 480 * 8) {
        float wt = recomp_wide_target();
        if (wt > 1.8f && fabsf((float)rw / (float)rh - 16.0f / 9.0f) < 0.05f) {
            /* a 16:9 resolution with ultrawide on: same height, the width of the wider picture (the surface is the
             * gameplay picture; menus show it squeezed into 16:9) */
            unsigned nw = (unsigned)((float)rh * wt + 0.5f);
            rw = nw > 640 * 8 ? 640 * 8 : nw;
        }
        s_sx = (float)rw / 640.0f;
        s_sy = (float)rh / 480.0f;
    } else {
        int v = e ? atoi(e) : 1;
        s_sx = s_sy = (float)(v < 1 ? 1 : v > 4 ? 4 : v);
    }
    s_scaled = s_sx != 1.0f || s_sy != 1.0f;
    if (s_scaled)
        fprintf(stderr, "[NV2A-GPU] drawing at %.3gx%.3g the guest resolution"
                        " (%ux%u for 640x480)\n", s_sx, s_sy, SC_W(640), SC_H(480));
}

int nv2a_gpu_enabled(void)
{
    if (s_on < 0) {
        const char *e = getenv("RECOMP_GPU");
        s_on = (e && *e && *e != '0') ? gpu_init() : 0;
        if (s_on > 0)
            pss_preload_gate();
    }
    return s_on;
}

#include "gpu_prof.inl"             /* [GPUT]: the card's time per kind of work, development only */

/* GPU time per frame, from timestamp queries read a few frames late (never
 * waited on). RECOMP_GPU_STATS only. */
#define TQ_RING 4
static struct { ID3D11Query *dis, *t0, *t1; int busy; } s_tq[TQ_RING];
static int s_tq_cur = -1;

static void gpu_time_frame(void)
{
    int i;
    /* Close the frame being timed. */
    if (s_tq_cur >= 0) {
        gp_close();
        ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_tq[s_tq_cur].t1);
        ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_tq[s_tq_cur].dis);
        s_tq[s_tq_cur].busy = 1;
    }
    /* Collect whatever finished. */
    for (i = 0; i < TQ_RING; i++) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 a, b;
        if (!s_tq[i].busy)
            continue;
        if (ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)s_tq[i].dis, &dj,
                                        sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        if (ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)s_tq[i].t0, &a,
                                        sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
            && ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)s_tq[i].t1, &b,
                                           sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
            && !dj.Disjoint && dj.Frequency) {
            s_st.gpu_ms += (double)(b - a) * 1000.0 / (double)dj.Frequency;
            s_st.gpu_frames++;
            gp_collect(i, a, b, dj.Frequency);
        }
        s_tq[i].busy = 0;
    }
    /* Open the next one in a free slot. */
    s_tq_cur = -1;
    for (i = 0; i < TQ_RING; i++)
        if (!s_tq[i].busy) {
            if (!s_tq[i].dis) {
                D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
                D3D11_QUERY_DESC qt = { D3D11_QUERY_TIMESTAMP, 0 };
                ID3D11Device_CreateQuery(s_dev, &qd, &s_tq[i].dis);
                ID3D11Device_CreateQuery(s_dev, &qt, &s_tq[i].t0);
                ID3D11Device_CreateQuery(s_dev, &qt, &s_tq[i].t1);
            }
            if (!s_tq[i].dis || !s_tq[i].t0 || !s_tq[i].t1)
                return;
            ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)s_tq[i].dis);
            ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_tq[i].t0);
            s_tq_cur = i;
            gp_open(i);
            return;
        }
}

extern uint64_t g_pb_walk_ns;          /* nv2a_pb_scan.c */
static void prof_report(void);         /* RECOMP_GPU_PROF, below */

static uint64_t s_present_ns;                  /* time spent inside Present: part of the executor time, long when the graphics card is the limit */
volatile unsigned long g_nv2a_exec_tid;        /* for the RECOMP_SAMPLE sampler (main.c) */

static void wpn_tick(void);                    /* the weapon lighting block, after the blit code */
void nv2a_gpu_frame(void)
{
    static int stats = -1;
    static double t0;
    if (s_on > 0 && (s_pre_active || s_pre_req))
        pss_preload_tick();
    if (stats < 0)
        stats = getenv("RECOMP_GPU_STATS") != NULL;
    if (s_on > 0) {
        gpu_time_frame();
        gp_report();
        g_nv2a_exec_tid = GetCurrentThreadId();
    }
    if (!stats && s_on > 0) {                            /* [FPS] every 5 s: where the time of a frame goes, and what the window was doing */
        static double ft0, fprev, fworst;
        static uint64_t fw0, fp0;
        static unsigned fn;
        double t = now_ms();
        if (fn && t - fprev > fworst)
            fworst = t - fprev;
        fprev = t;
        if (!ft0) {
            ft0 = t;
            fw0 = g_pb_walk_ns;
        } else if (++fn && t - ft0 > 5000.0) {
            HWND w = GetForegroundWindow();
            DWORD pid = 0;
            RECT r = { 0, 0, 0, 0 };
            if (w) {
                GetWindowThreadProcessId(w, &pid);
                GetClientRect(w, &r);
            }
            fprintf(stderr, "[FPS] %.0f fps | frame %.1f ms, worst %.1f | GPU %.1f ms | executor %.1f ms (in Present %.1f) | window in front: %s %ldx%ld\n", fn * 1000.0 / (t - ft0),
                    (t - ft0) / fn, fworst, s_st.gpu_frames ? s_st.gpu_ms / s_st.gpu_frames : 0.0, (double)(g_pb_walk_ns - fw0) / fn / 1e6,
                    (double)(s_present_ns - fp0) / fn / 1e6,
                    pid == GetCurrentProcessId() ? "the game" : "ANOTHER PROGRAM", r.right, r.bottom);
            s_st.gpu_ms = 0.0;
            s_st.gpu_frames = 0;
            fn = 0;
            fworst = 0.0;
            ft0 = t;
            fw0 = g_pb_walk_ns;
            fp0 = s_present_ns;
        }
    }
    if (stats && s_frame % 60 == 0) {
        double t = now_ms();
        fprintf(stderr, "[NV2A-GPU] 60 frames in %.0f ms: %u draws,"
                " %u readbacks %.1f ms, %u uploads %.1f ms (new %u stale %u"
                " cpu %u), %u textures, %u surface samples (%u copied);"
                " map wait %.1f ms, GPU %.2f ms/frame, walk %.2f ms/frame\n",
                t0 ? t - t0 : 0.0, s_st.draws, s_st.readbacks,
                s_st.readback_ms, s_st.uploads, s_st.upload_ms, s_st.up_new,
                s_st.up_stale, s_st.up_hash, s_st.textures, s_st.rtt,
                s_st.rtt_copies, s_st.map_ms,
                s_st.gpu_frames ? s_st.gpu_ms / s_st.gpu_frames : 0.0,
                g_pb_walk_ns / 60.0 / 1e6);
        {
            extern void nv2a_pb_exec_prof_report(double, double);
            extern void nv2a_pb_flush_prof_report(void);
            static double prof_ms = -1.0;
            if (prof_ms < 0.0) {
                const char *e = getenv("RECOMP_EXEC_PROF_MS");
                prof_ms = e ? atof(e) : 12.0;
            }
            nv2a_pb_exec_prof_report(g_pb_walk_ns / 60.0 / 1e6, prof_ms);
            extern void nv2a_pb_gather_prof_report(void);
            nv2a_pb_gather_prof_report();
            nv2a_pb_flush_prof_report();
        }
        g_pb_walk_ns = 0;
        prof_report();
        memset(&s_st, 0, sizeof s_st);
        t0 = t;
    }
    wpn_tick();
    {   /* RECOMP_AO=0..3 sets the ambient occlusion level once, at the first frame (the debug launcher); the F1 row changes it after */
        static int env_done;
        if (!env_done) {
            const char *e = getenv("RECOMP_AO");
            env_done = 1;
            if (e && *e)
                g_gpu_ao = atoi(e) < 0 ? 0 : atoi(e) > 3 ? 3 : atoi(e);
            e = getenv("RECOMP_CS");
            if (e && *e)
                g_gpu_cs = atoi(e) < 0 ? 0 : atoi(e) > 3 ? 3 : atoi(e);
            e = getenv("RECOMP_SPEC");
            if (e && *e)
                g_gpu_spec = atoi(e) < 0 ? 0 : atoi(e) > 3 ? 3 : atoi(e);
            e = getenv("RECOMP_SKY");
            if (e && *e)
                g_gpu_sky = atoi(e) < 0 ? 0 : atoi(e) > 2 ? 2 : atoi(e);
            e = getenv("RECOMP_XLIGHT");
            if (e && *e)
                g_gpu_xl = atoi(e) < 0 ? 0 : atoi(e) > 3 ? 3 : atoi(e);
            e = getenv("RECOMP_MBLUR");
            if (e && *e)
                g_gpu_mb = atoi(e) < 0 ? 0 : atoi(e) > 4 ? 4 : atoi(e);
        }
    }
    if (AO_ON)
        ao_log();
    s_ao_draws = 0;
    if (++s_frame == 0)
        s_frame = 1;
}

/* ---- guest memory helpers ----------------------------------------------- */

static uint8_t *guest(uint32_t va)
{
    return (uint8_t *)xbox_GetMemoryOffset() + va;
}

static uint64_t hash_bytes(const uint8_t *p, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ull;
    size_t i;
    for (i = 0; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

static uint32_t from565(uint16_t v)
{
    uint32_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
    return 0xFF000000u | (((r << 3) | (r >> 2)) << 16)
         | (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
}

/* ---- surfaces ----------------------------------------------------------- */

typedef struct {
    int used;
    Nv2aGpuSurface d;
    ID3D11Texture2D *tex, *staging;
    ID3D11RenderTargetView *rtv;
    ID3D11ShaderResourceView *srv;   /* made on first use as a texture */
    int dirty;              /* the GPU has writes the guest copy lacks */
    int stale;              /* the guest copy has writes the GPU lacks */
    uint64_t hash;          /* of the guest bytes when last in step */
    uint32_t checked;       /* s_frame of the last hash check */
} GpuSurf;

#define GPU_SURFS 32
static GpuSurf s_surf[GPU_SURFS];

static uint32_t surf_lo(const Nv2aGpuSurface *d) { return d->va & 0x0FFFFFFFu; }
static uint32_t surf_bytes(const Nv2aGpuSurface *d)
{
    return d->swizzled ? d->width * d->height * d->bpp : d->pitch * d->height;
}
static int overlaps(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    return a < b + bn && b < a + an;
}

/* Guest-size textures, one per size: a scaled surface's upload lands here
 * and is enlarged into the surface, its read-back is averaged down here. */
static struct {
    UINT w, h;
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
    ID3D11RenderTargetView *rtv;
} s_one[8];

static int one_get(UINT w, UINT h)
{
    int i, k = -1;
    for (i = 0; i < 8; i++) {
        if (s_one[i].tex && s_one[i].w == w && s_one[i].h == h)
            return i;
        if (k < 0 && !s_one[i].tex)
            k = i;
    }
    if (k < 0) {
        k = 0;
        ID3D11ShaderResourceView_Release(s_one[0].srv);
        ID3D11RenderTargetView_Release(s_one[0].rtv);
        ID3D11Texture2D_Release(s_one[0].tex);
        memset(&s_one[0], 0, sizeof s_one[0]);
    }
    {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_one[k].tex)))
            return -1;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_one[k].tex,
                                                         NULL, &s_one[k].srv))
            || FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_one[k].tex,
                                                          NULL, &s_one[k].rtv))) {
            if (s_one[k].srv) ID3D11ShaderResourceView_Release(s_one[k].srv);
            ID3D11Texture2D_Release(s_one[k].tex);
            memset(&s_one[k], 0, sizeof s_one[k]);
            return -1;
        }
        s_one[k].w = w;
        s_one[k].h = h;
    }
    return k;
}

static void surf_upload(GpuSurf *s)
{
    const Nv2aGpuSurface *d = &s->d;
    const uint8_t *src = guest(d->va);
    uint32_t w = d->width, h = d->height, x, y;
    double t0 = now_ms();

    ID3D11Resource *dst = (ID3D11Resource *)s->tex;
    int one = -1;

    s_st.uploads++;
    if (s_scaled) {
        one = one_get(w, h);
        if (one < 0)
            return;
        dst = (ID3D11Resource *)s_one[one].tex;
    }
    if (!d->swizzled && d->bpp == 4) {
        ID3D11DeviceContext_UpdateSubresource(s_ctx, dst, 0, NULL, src, d->pitch, 0);
    } else {
        uint32_t *tmp = (uint32_t *)malloc((size_t)w * h * 4);
        if (!tmp)
            return;
        if (d->swizzled) {
            uint32_t mx, my, oy = 0;
            xbox_swizzle_masks(w, h, &mx, &my);
            for (y = 0; y < h; y++) {
                uint32_t ox = 0;
                for (x = 0; x < w; x++) {
                    uint32_t i = oy | ox;
                    tmp[(size_t)y * w + x] = d->bpp == 4
                        ? ((const uint32_t *)src)[i]
                        : from565(((const uint16_t *)src)[i]);
                    ox = (ox - mx) & mx;
                }
                oy = (oy - my) & my;
            }
        } else {
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                    tmp[(size_t)y * w + x] =
                        from565(((const uint16_t *)(src + (size_t)y * d->pitch))[x]);
        }
        ID3D11DeviceContext_UpdateSubresource(s_ctx, dst, 0, NULL, tmp, w * 4, 0);
        free(tmp);
    }
    if (one >= 0)                       /* enlarged, each pixel a block */
        scale_blit(s_one[one].srv, s->rtv, SC_W(w), SC_H(h), 0);
    s->hash = hash_bytes(src, surf_bytes(d));
    s->stale = 0;
    s_st.upload_ms += now_ms() - t0;
}

static void surf_readback(GpuSurf *s)
{
    const Nv2aGpuSurface *d = &s->d;
    D3D11_MAPPED_SUBRESOURCE m;
    uint8_t *dst = guest(d->va);
    uint32_t w = d->width, h = d->height, x, y;
    double t0;

    if (!s->dirty)
        return;
    t0 = now_ms();
    s_st.readbacks++;
    if (!s->staging) {
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D_GetDesc(s->tex, &td);
        td.Width = w;                   /* guest size, whatever the scale */
        td.Height = h;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s->staging)))
            return;
    }
    if (s_scaled) {
        int one = one_get(w, h);
        if (one < 0)
            return;
        if (!s->srv && FAILED(ID3D11Device_CreateShaderResourceView(
                                   s_dev, (ID3D11Resource *)s->tex, NULL, &s->srv)))
            return;
        scale_blit(s->srv, s_one[one].rtv, w, h, 1);
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s->staging,
                                         (ID3D11Resource *)s_one[one].tex);
    } else
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s->staging,
                                         (ID3D11Resource *)s->tex);
    {
        double tm = now_ms();
        HRESULT hr = ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s->staging, 0,
                                             D3D11_MAP_READ, 0, &m);
        s_st.map_ms += now_ms() - tm;
        if (FAILED(hr))
            return;
    }
    if (d->swizzled) {
        uint32_t mx, my, oy = 0;
        xbox_swizzle_masks(w, h, &mx, &my);
        for (y = 0; y < h; y++) {
            const uint32_t *row = (const uint32_t *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch);
            uint32_t ox = 0;
            for (x = 0; x < w; x++) {
                uint32_t i = oy | ox, c = row[x];
                if (d->bpp == 4)
                    ((uint32_t *)dst)[i] = c;
                else
                    ((uint16_t *)dst)[i] = (uint16_t)(((c >> 8) & 0xF800)
                        | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
                ox = (ox - mx) & mx;
            }
            oy = (oy - my) & my;
        }
    } else {
        for (y = 0; y < h; y++) {
            const uint32_t *row = (const uint32_t *)((const uint8_t *)m.pData + (size_t)y * m.RowPitch);
            uint8_t *out = dst + (size_t)y * d->pitch;
            if (d->bpp == 4) {
                memcpy(out, row, (size_t)w * 4);
            } else {
                for (x = 0; x < w; x++) {
                    uint32_t c = row[x];
                    ((uint16_t *)out)[x] = (uint16_t)(((c >> 8) & 0xF800)
                        | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
                }
            }
        }
    }
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s->staging, 0);
    s->dirty = 0;
    s->hash = hash_bytes(dst, surf_bytes(d));
    s->checked = s_frame;
    s_st.readback_ms += now_ms() - t0;
}

static void surf_free(GpuSurf *s)
{
    if (s->srv) ID3D11ShaderResourceView_Release(s->srv);
    if (s->rtv) ID3D11RenderTargetView_Release(s->rtv);
    if (s->tex) ID3D11Texture2D_Release(s->tex);
    if (s->staging) ID3D11Texture2D_Release(s->staging);
    memset(s, 0, sizeof *s);
}

/* The GPU copy of a surface, current with the guest copy. */
static GpuSurf *surf_get(const Nv2aGpuSurface *d)
{
    GpuSurf *s = NULL, *freeslot = NULL;
    int i;

    for (i = 0; i < GPU_SURFS; i++) {
        GpuSurf *c = &s_surf[i];
        if (!c->used) {
            if (!freeslot) freeslot = c;
            continue;
        }
        /* A linear surface's height is the clip's bottom, which a title
         * can lower for one pass: the taller copy serves. And one image can
         * be drawn swizzled in one pass and linear in the next (MoH: European
         * Assault's 128x128 targets): the pixels are the same, only their
         * order in guest memory differs, so it is one surface, written back
         * in the layout last drawn in. Two copies thrashed -- read back,
         * freed and re-uploaded thirty times a frame. */
        if (c->d.va == d->va && c->d.pitch == d->pitch && c->d.bpp == d->bpp
            && c->d.width == d->width && c->d.height >= d->height) {
            s = c;
            if (c->d.swizzled != d->swizzled) {
                c->d.swizzled = d->swizzled;
                /* The GPU copy is the image; the guest copy is in the old
                 * order now, so the next sync must write it out again. */
                c->dirty = 1;
            }
            break;
        }
    }
    if (s) {
        if (s->stale) {
            s_st.up_stale++;
            surf_upload(s);
        } else if (!s->dirty && s->checked != s_frame) {
            /* Once a frame: has the CPU written it since it was in step? */
            if (hash_bytes(guest(d->va), surf_bytes(d)) != s->hash) {
                s_st.up_hash++;
                surf_upload(s);
            }
            s->checked = s_frame;
        }
        return s;
    }
    /* A new shape: whatever else covered these bytes goes, written back
     * first if it held the only copy of something. */
    for (i = 0; i < GPU_SURFS; i++) {
        GpuSurf *c = &s_surf[i];
        if (c->used && overlaps(surf_lo(&c->d), surf_bytes(&c->d),
                                surf_lo(d), surf_bytes(d))) {
            static int shown;
            if (shown < 40 && getenv("RECOMP_GPU_STATS")) {
                shown++;
                fprintf(stderr, "[NV2A-GPU] surface %08X %ux%u bpp %u pitch %u%s"
                        " replaces %08X %ux%u bpp %u pitch %u%s (dirty %d)\n",
                        d->va, d->width, d->height, d->bpp, d->pitch,
                        d->swizzled ? " swz" : "", c->d.va, c->d.width,
                        c->d.height, c->d.bpp, c->d.pitch,
                        c->d.swizzled ? " swz" : "", c->dirty);
            }
            surf_readback(c);
            surf_free(c);
            if (!freeslot) freeslot = c;
        }
    }
    if (!freeslot) {
        /* Full: drop the first one not holding unsynced pixels. */
        for (i = 0; i < GPU_SURFS && !freeslot; i++) {
            surf_readback(&s_surf[i]);
            surf_free(&s_surf[i]);
            freeslot = &s_surf[i];
        }
    }
    s = freeslot;
    {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = SC_W(d->width);
        td.Height = SC_H(d->height);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s->tex)))
            return NULL;
        if (FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s->tex,
                                                       NULL, &s->rtv))) {
            ID3D11Texture2D_Release(s->tex);
            s->tex = NULL;
            return NULL;
        }
    }
    s->used = 1;
    s->d = *d;
    s->dirty = 0;
    s_st.up_new++;
    surf_upload(s);
    s->checked = s_frame;
    return s;
}

/* The surface a texture can be sampled from, if the GPU holds one: same
 * address, texel size and layout, and the texture inside it. Not one the
 * CPU has written since (stale): that one's pixels are in guest memory. */
static GpuSurf *surf_for_texture(uint32_t va, uint32_t bpp, uint32_t w,
                                 uint32_t h, uint32_t pitch, int swz)
{
    int i;
    va &= 0x0FFFFFFFu;
    for (i = 0; i < GPU_SURFS; i++) {
        GpuSurf *c = &s_surf[i];
        if (!c->used || c->stale || surf_lo(&c->d) != va || c->d.bpp != bpp)
            continue;
        if (swz ? (c->d.width == w && c->d.height == h)
                : (c->d.pitch == pitch && w <= c->d.width && h <= c->d.height))
            return c;
    }
    return NULL;
}

int nv2a_gpu_surface_texture(uint32_t va, uint32_t bpp, uint32_t w, uint32_t h,
                             uint32_t pitch, int swizzled)
{
    static int no_rtt = -1;
    if (no_rtt < 0)
        no_rtt = getenv("RECOMP_GPU_NO_RTT") != NULL;
    if (s_on <= 0 || no_rtt)
        return 0;
    return surf_for_texture(va, bpp, w, h, pitch, swizzled) != NULL;
}

/* A copy of the surface being drawn into, for a batch that samples its own
 * target (the GPU cannot read and write one texture in one draw). One per
 * size, reused. */
static struct { uint32_t w, h; ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; } s_scratch[8];

static ID3D11ShaderResourceView *scratch_copy(GpuSurf *s)
{
    int i, slot = -1;
    for (i = 0; i < 8; i++) {
        if (s_scratch[i].tex && s_scratch[i].w == s->d.width && s_scratch[i].h == s->d.height) {
            slot = i;
            break;
        }
        if (slot < 0 && !s_scratch[i].tex)
            slot = i;
    }
    if (slot < 0)
        slot = 0;
    if (!s_scratch[slot].tex || s_scratch[slot].w != s->d.width
        || s_scratch[slot].h != s->d.height) {
        D3D11_TEXTURE2D_DESC td;
        if (s_scratch[slot].srv) ID3D11ShaderResourceView_Release(s_scratch[slot].srv);
        if (s_scratch[slot].tex) ID3D11Texture2D_Release(s_scratch[slot].tex);
        memset(&s_scratch[slot], 0, sizeof s_scratch[slot]);
        ID3D11Texture2D_GetDesc(s->tex, &td);
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_scratch[slot].tex)))
            return NULL;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_scratch[slot].tex,
                                                         NULL, &s_scratch[slot].srv)))
            return NULL;
        s_scratch[slot].w = s->d.width;
        s_scratch[slot].h = s->d.height;
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_scratch[slot].tex,
                                     (ID3D11Resource *)s->tex);
    s_st.rtt_copies++;
    return s_scratch[slot].srv;
}

void nv2a_gpu_sync_range(uint32_t va, uint32_t bytes)
{
    uint32_t lo = va & 0x0FFFFFFFu;
    int i;
    if (s_on <= 0)
        return;
    for (i = 0; i < GPU_SURFS; i++) {
        GpuSurf *c = &s_surf[i];
        if (c->used && c->dirty
            && overlaps(surf_lo(&c->d), surf_bytes(&c->d), lo, bytes))
            surf_readback(c);
    }
}

void nv2a_gpu_cpu_write(uint32_t va, uint32_t bytes, int after)
{
    uint32_t lo = va & 0x0FFFFFFFu;
    int i;
    if (s_on <= 0)
        return;
    if (!after) {
        nv2a_gpu_sync_range(va, bytes);
        return;
    }
    for (i = 0; i < GPU_SURFS; i++) {
        GpuSurf *c = &s_surf[i];
        if (c->used && overlaps(surf_lo(&c->d), surf_bytes(&c->d), lo, bytes))
            c->stale = 1;
    }
}

/* ---- depth buffers ------------------------------------------------------ */

typedef struct {
    int used;
    uint32_t va, w, h, last;
    ID3D11Texture2D *tex;
    ID3D11DepthStencilView *dsv;
    ID3D11DepthStencilView *dsv_ro;  /* read-only view: the AO composite tests the "no depth here" stencil mark while it samples the plane */
    ID3D11ShaderResourceView *srv;   /* the depth plane as a texture (ambient occlusion reads it) */
} GpuDepth;

#define GPU_DEPTHS 16
static GpuDepth s_depth[GPU_DEPTHS];
static uint32_t s_depth_tick;

static GpuDepth *depth_get(uint32_t va, uint32_t w, uint32_t h)
{
    GpuDepth *z = NULL;
    int i;
    va &= 0x0FFFFFFFu;
    for (i = 0; i < GPU_DEPTHS; i++)
        if (s_depth[i].used && s_depth[i].va == va && s_depth[i].w == w
            && s_depth[i].h == h) {
            s_depth[i].last = ++s_depth_tick;
            return &s_depth[i];
        }
    for (i = 0; i < GPU_DEPTHS; i++)
        if (!s_depth[i].used || !z || s_depth[i].last < z->last) {
            z = &s_depth[i];
            if (!z->used)
                break;
        }
    if (z->used) {
        if (z->srv)
            ID3D11ShaderResourceView_Release(z->srv);
        if (z->dsv_ro)
            ID3D11DepthStencilView_Release(z->dsv_ro);
        ID3D11DepthStencilView_Release(z->dsv);
        ID3D11Texture2D_Release(z->tex);
        memset(z, 0, sizeof *z);
    }
    {
        D3D11_TEXTURE2D_DESC td;
        D3D11_DEPTH_STENCIL_VIEW_DESC dv;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv;
        memset(&td, 0, sizeof td);
        td.Width = SC_W(w);
        td.Height = SC_H(h);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R24G8_TYPELESS;       /* typeless: the depth view and the AO's shader view read the same plane */
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &z->tex))) {
            td.BindFlags = D3D11_BIND_DEPTH_STENCIL;  /* a driver that will not share them: the old plain depth buffer, no AO */
            td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &z->tex)))
                return NULL;
            if (FAILED(ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)z->tex, NULL, &z->dsv))) {
                ID3D11Texture2D_Release(z->tex);
                z->tex = NULL;
                return NULL;
            }
        } else {
            memset(&dv, 0, sizeof dv);
            dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            if (FAILED(ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)z->tex, &dv, &z->dsv))) {
                ID3D11Texture2D_Release(z->tex);
                z->tex = NULL;
                return NULL;
            }
            memset(&sv, 0, sizeof sv);
            sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sv.Texture2D.MipLevels = 1;
            if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)z->tex, &sv, &z->srv)))
                z->srv = NULL;
            dv.Flags = D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL;
            if (FAILED(ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)z->tex, &dv, &z->dsv_ro)))
                z->dsv_ro = NULL;
        }
    }
    /* The software buffer starts at "infinitely far". */
    ID3D11DeviceContext_ClearDepthStencilView(s_ctx, z->dsv,
                                              D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                              1.0f, 0);
    z->used = 1;
    z->va = va;
    z->w = w;
    z->h = h;
    z->last = ++s_depth_tick;
    return z;
}

/* PUFF DEPTH: the blood puffs and the smoke grenade cloud are drawn at present time, over the finished picture, so without help they paint over
 * walls and bodies. The world's depth is complete just before the game clears it for the weapon pass (nv2a_gpu_clear): while any puff is alive
 * (s_pd_on, set by the puff drawers) that plane is copied into s_pd_tex, and the puff pixel shaders fade each pixel by how far the stored surface
 * lies behind the puff's centre (a soft edge, thickness = the puff's radius). Needs the projection (s_ao_A / s_ao_B); without it the shaders skip it. */
static ID3D11Texture2D *s_pd_tex;
static ID3D11ShaderResourceView *s_pd_srv;
/* The world copy already contains the stencil plane, including early actors. */
static ID3D11ShaderResourceView *fx_stencil, *fx_late_stencil;
#define FX_ACTOR_BIT 0x40u
#define FX_CB_FLOATS 144
static UINT s_pd_w, s_pd_h;
static GpuDepth *s_pd_z;
static unsigned s_pd_draws;
static volatile int s_pd_on;
static volatile int s_pd_seen;
static DWORD s_pd_stamp;
static float s_pd_uvx = 1.0f, s_pd_uvy = 1.0f;     /* the part of the scene texture the frame shows (set by present) */
static ID3D11Texture2D *s_pd2_tex;                 /* the plane as it is at present time: after the weapon pass it holds the weapon (and what the game draws after the clear) */
static ID3D11ShaderResourceView *s_pd2_srv;
static int s_pd_mid;                               /* a mid-frame depth clear (the weapon pass's) was copied this frame */
static int s_drop_depth_valid, s_drop_marks;
static int s_pd_late_ok;                           /* s_pd2_tex holds this frame's late plane */
static unsigned s_pd_post;                         /* diagnostics: world-like draws seen after the mid clear, before present */
static unsigned s_pd_caps, s_pd_pre_sum, s_pd_post_sum;

static volatile int s_wpn_level = 2;  /* Weapon Lighting: Off / Low / Normal / High */
static uint32_t s_wpn_draw_frame, s_wr_depth_frame;
static int s_wr_mapped;
extern volatile int g_light_fx[5];
static GpuSurf *fx_scene;
static void fx_before_hud(void);
static int fx_enabled(void){
    return g_light_fx[0] || g_light_fx[2] || g_light_fx[3] || g_light_fx[4];
}
int nv2a_gpu_pd_on(void) { return fx_enabled() || s_pd_on || gib_any() || (!s_wr_mapped && s_wpn_level > 0 && s_frame - s_wpn_draw_frame < 8u); }

static void pd_capture(GpuDepth *z)
{
    D3D11_TEXTURE2D_DESC td;
    if (!z || !z->tex || !z->srv || s_pd_z != z)
        return;
    if (s_pd_draws<24u)
        return;
    s_pd_pre_sum += s_pd_draws;
    s_pd_post_sum += s_pd_post;
    s_pd_post = 0;
    s_pd_draws = 0;
    s_pd_mid = 1;
    if (++s_pd_caps % 600u == 0)
        fprintf(stderr, "[PD] %u world depth copies; per copy %u draws before the weapon clear, %u world-like draws after it\n", s_pd_caps,
                s_pd_pre_sum / 600u, s_pd_post_sum / 600u), s_pd_pre_sum = s_pd_post_sum = 0;
    ID3D11Texture2D_GetDesc(z->tex, &td);
    if (td.Format != DXGI_FORMAT_R24G8_TYPELESS)
        return;
    if (!s_pd_tex || s_pd_w != td.Width || s_pd_h != td.Height) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sv;
        if (s_pd_srv) { ID3D11ShaderResourceView_Release(s_pd_srv); s_pd_srv = NULL; }
        if (fx_stencil) { ID3D11ShaderResourceView_Release(fx_stencil); fx_stencil = NULL; }
        if (s_pd_tex) { ID3D11Texture2D_Release(s_pd_tex); s_pd_tex = NULL; }
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_pd_tex))) {
            s_pd_tex = NULL;
            return;
        }
        memset(&sv, 0, sizeof sv);
        sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_pd_tex, &sv, &s_pd_srv))) {
            ID3D11Texture2D_Release(s_pd_tex);
            s_pd_tex = NULL;
            s_pd_srv = NULL;
            return;
        }
        sv.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_pd_tex, &sv, &fx_stencil)))
            fx_stencil=NULL;
        s_pd_w = td.Width;
        s_pd_h = td.Height;
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_pd_tex, (ID3D11Resource *)z->tex);
    s_pd_stamp = GetTickCount();
    s_wr_depth_frame = s_frame;
    s_pd_cap_ok = 1;
}

/* Called by the executor at the weapon pass's END marker (before the HUD, whose quads also write depth): the plane now holds the weapon only. */
void nv2a_gpu_pd_late(void)
{
    D3D11_TEXTURE2D_DESC a, b;
    if ((!s_pd_on && !fx_enabled()) || !s_pd_mid || !s_pd_tex || !s_pd_z || !s_pd_z->tex)
        return;
    ID3D11Texture2D_GetDesc(s_pd_tex, &b);
    if (s_pd2_tex) {
        ID3D11Texture2D_GetDesc(s_pd2_tex, &a);
        if (a.Width != b.Width || a.Height != b.Height) {
            ID3D11ShaderResourceView_Release(s_pd2_srv);
            if(fx_late_stencil){ ID3D11ShaderResourceView_Release(fx_late_stencil); fx_late_stencil=NULL; }
            ID3D11Texture2D_Release(s_pd2_tex);
            s_pd2_srv = NULL; s_pd2_tex = NULL;
        }
    }
    if (!s_pd2_tex) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sv;
        memset(&sv, 0, sizeof sv);
        sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &b, NULL, &s_pd2_tex))
            || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_pd2_tex, &sv, &s_pd2_srv))) {
            if (s_pd2_tex) { ID3D11Texture2D_Release(s_pd2_tex); s_pd2_tex = NULL; }
            s_pd2_srv = NULL;
            return;
        }
        sv.Format=DXGI_FORMAT_X24_TYPELESS_G8_UINT;
        if(FAILED(ID3D11Device_CreateShaderResourceView(s_dev,(ID3D11Resource *)s_pd2_tex,&sv,&fx_late_stencil)))
            fx_late_stencil=NULL;
    }
    {
    int gp_ = gp_push(GP_DEPTHCOPY);
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_pd2_tex, (ID3D11Resource *)s_pd_z->tex);
    s_pd_late_ok = 1;
    gp_set(GP_LENSFX);
    fx_before_hud();
    gp_set(gp_);
    if(!s_pd_on) return;
    gp_set(GP_PRINTS);
    winter_print_late();
    gp_set(GP_POOL);
    flow_late();
    gp_set(gp_);
    }
}

/* ---- textures ----------------------------------------------------------- */

typedef struct {
    uint32_t version, w, h, levels;
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} GpuTex;

#define GPU_TEX_SLOTS 1050     /* 1049 Mosin V4, 1046..1048 Sten HD, 1043..1045 MP28 HD, 1042 radio, 1034..1041 high-poly body, 1031..1033 holes and limbs, 1029..1030 healing, 1025..1028 co-op body, 1024 stump, 0..1023 game textures */
static GpuTex s_tex[GPU_TEX_SLOTS];

static ID3D11ShaderResourceView *tex_get(const Nv2aGpuTexture *t)
{
    GpuTex *g;
    if (!t->valid || t->slot >= GPU_TEX_SLOTS || !t->argb)
        return NULL;
    g = &s_tex[t->slot];
    if (g->srv && g->version == t->version && g->w == t->lv_w[0]
        && g->h == t->lv_h[0] && g->levels == t->levels)
        return g->srv;
    if (g->srv) ID3D11ShaderResourceView_Release(g->srv);
    if (g->tex) ID3D11Texture2D_Release(g->tex);
    memset(g, 0, sizeof *g);
    s_st.textures++;
    {
        D3D11_TEXTURE2D_DESC td;
        D3D11_SUBRESOURCE_DATA init[16];
        uint32_t lv, n = t->levels ? t->levels : 1;
        if (n > 16) n = 16;
        memset(&td, 0, sizeof td);
        td.Width = t->lv_w[0];
        td.Height = t->lv_h[0];
        td.MipLevels = n;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        for (lv = 0; lv < n; lv++) {
            init[lv].pSysMem = t->argb + t->lv_off[lv];
            init[lv].SysMemPitch = t->lv_w[lv] * 4;
            init[lv].SysMemSlicePitch = 0;
        }
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, init, &g->tex)))
            return NULL;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)g->tex,
                                                         NULL, &g->srv))) {
            ID3D11Texture2D_Release(g->tex);
            g->tex = NULL;
            return NULL;
        }
        g->version = t->version;
        g->w = t->lv_w[0];
        g->h = t->lv_h[0];
        g->levels = n;
    }
    return g->srv;
}

/* ---- state object caches ------------------------------------------------ */

#define STATE_CACHE 64

/* Set live by the title's settings screen: anisotropic filtering level (1 = off, 2..16) for the
 * game's linear-filtered textures, and FXAA on the frame as it is presented. */
volatile int g_gpu_aniso = 1;
volatile int g_gpu_rtest;                 /* DIAGNOSTIC (F1 "Render test"): 1 base mip only, 2 alpha test off, 3 fog off */
volatile int g_gpu_fxaa = 0;
volatile int g_light_fx[5]={100,0,100,100,100};   /* lens flare, (unused), starburst, lens dirt, light dazzle: percent 0..200, 100 = normal */
/* Picture grade applied in the present blit (one pass that already runs). Every value is 0..100 and 50 = untouched:
 * gamma 0..100 = 1/2 .. 2 (exponential, 50 = 1), contrast 0..100 = x0.5 .. x1.5, brightness 0..100 = -0.25 .. +0.25 of the range,
 * saturation 0..100 = grey .. x2. All four at 50 = the shader skips the grade. */
volatile int g_gpu_gamma = 50;
volatile int g_gpu_contrast = 50;
volatile int g_gpu_brightness = 50;
volatile int g_gpu_saturation = 50;
/* The game's own bloom (the 64x64 glow picture added over the scene): 0 Off, 1 Low, 2 Medium, 3 Game. Its blur chain leaves a
 * one-texel ripple that shows as vertical bands round a small bright thing (an ammo pickup) in a dark scene. Off (the
 * default, his choice: no menu row) skips the glow's draw altogether; the other levels smooth and dither it (shader variant
 * 0x424C4D02, kept for a later switch) and still show as brighter, as the glow is also a global brightening. */
volatile int g_gpu_bloom = 0;
/* PARALLAX on the opaque world draws (walls, floors, ground): 0 Off, 1 Low (one shifted sample), 2 Medium (8 steps), 3 High (16 steps).
 * The pixel shader needs the world view's half angles (the game side reports them every frame in nv2a_gpu_world_view, the same
 * place that widens the fov); no report for 30 frames (a menu, a loading screen) = no parallax. Depth in metres and the fade
 * distance are fixed here; RECOMP_PARALLAX_DEPTH / RECOMP_PARALLAX_FADE change them without a rebuild. */
volatile int g_gpu_parallax = 0;
static volatile float s_plx_tan_h = 0.7f, s_plx_tan_v = 0.525f;
static volatile uint32_t s_plx_frame;
static uint32_t s_plx_marked, s_plx_sent, s_plx_ready, s_plx_pending;   /* [PLXGPU] diagnostics */
void nv2a_gpu_world_view(float tan_h, float tan_v)
{
    if (tan_h > 0.05f && tan_h < 20.0f && tan_v > 0.05f && tan_v < 20.0f) {
        s_plx_tan_h = tan_h;
        s_plx_tan_v = tan_v;
        s_plx_frame = s_frame;
    }
}
void nv2a_gpu_parallax_config(int level) { g_gpu_parallax = level < 0 ? 0 : level > 3 ? 3 : level; }
uint32_t nv2a_gpu_world_view_age(void) { return s_plx_frame ? s_frame - s_plx_frame : 999999u; }   /* frames since the game side reported the world view (diagnostic) */
int  nv2a_gpu_parallax_level(void)
{
    int lv = g_gpu_parallax;
    if (lv <= 0 || s_frame - s_plx_frame > 30u)
        return 0;
    return lv > 3 ? 3 : lv;
}

static struct { D3D11_SAMPLER_DESC d; ID3D11SamplerState *o; } s_samp[STATE_CACHE];
static struct { D3D11_BLEND_DESC d; ID3D11BlendState *o; } s_blend[STATE_CACHE];
static struct { D3D11_DEPTH_STENCIL_DESC d; ID3D11DepthStencilState *o; } s_dss[STATE_CACHE];
static int s_nsamp, s_nblend, s_ndss;

static ID3D11SamplerState *sampler_get(const D3D11_SAMPLER_DESC *d)
{
    int i;
    for (i = 0; i < s_nsamp; i++)
        if (!memcmp(&s_samp[i].d, d, sizeof *d))
            return s_samp[i].o;
    i = s_nsamp < STATE_CACHE ? s_nsamp++ : STATE_CACHE - 1;
    if (s_samp[i].o) ID3D11SamplerState_Release(s_samp[i].o);
    s_samp[i].d = *d;
    s_samp[i].o = NULL;
    ID3D11Device_CreateSamplerState(s_dev, d, &s_samp[i].o);
    return s_samp[i].o;
}

static ID3D11BlendState *blend_get(const D3D11_BLEND_DESC *d)
{
    int i;
    for (i = 0; i < s_nblend; i++)
        if (!memcmp(&s_blend[i].d, d, sizeof *d))
            return s_blend[i].o;
    i = s_nblend < STATE_CACHE ? s_nblend++ : STATE_CACHE - 1;
    if (s_blend[i].o) ID3D11BlendState_Release(s_blend[i].o);
    s_blend[i].d = *d;
    s_blend[i].o = NULL;
    ID3D11Device_CreateBlendState(s_dev, d, &s_blend[i].o);
    return s_blend[i].o;
}

static ID3D11DepthStencilState *dss_get(const D3D11_DEPTH_STENCIL_DESC *d)
{
    int i;
    for (i = 0; i < s_ndss; i++)
        if (!memcmp(&s_dss[i].d, d, sizeof *d))
            return s_dss[i].o;
    i = s_ndss < STATE_CACHE ? s_ndss++ : STATE_CACHE - 1;
    if (s_dss[i].o) ID3D11DepthStencilState_Release(s_dss[i].o);
    s_dss[i].d = *d;
    s_dss[i].o = NULL;
    ID3D11Device_CreateDepthStencilState(s_dev, d, &s_dss[i].o);
    return s_dss[i].o;
}

static D3D11_TEXTURE_ADDRESS_MODE addr_mode(uint32_t m, int border)
{
    switch (m) {
    case 1:  return D3D11_TEXTURE_ADDRESS_WRAP;
    case 2:  return D3D11_TEXTURE_ADDRESS_MIRROR;
    case 4:  return border ? D3D11_TEXTURE_ADDRESS_BORDER : D3D11_TEXTURE_ADDRESS_CLAMP;
    default: return D3D11_TEXTURE_ADDRESS_CLAMP;
    }
}

static D3D11_BLEND blend_factor(uint32_t f, int alpha)
{
    switch (f) {
    case 0x0000: return D3D11_BLEND_ZERO;
    case 0x0001: return D3D11_BLEND_ONE;
    case 0x0300: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x0301: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x0302: return D3D11_BLEND_SRC_ALPHA;
    case 0x0303: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x0304: return D3D11_BLEND_DEST_ALPHA;
    case 0x0305: return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x0306: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x0307: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x0308: return D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default:     return f ? D3D11_BLEND_ONE : D3D11_BLEND_ZERO;
    }
}

static D3D11_BLEND_OP blend_op(uint32_t eq)
{
    switch (eq) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    default:     return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_COMPARISON_FUNC cmp_func(uint32_t f)
{
    /* GL_NEVER 0x200 .. GL_ALWAYS 0x207 are D3D11's 1..8 in the same order. */
    return (f >= 0x200 && f <= 0x207) ? (D3D11_COMPARISON_FUNC)(f - 0x200 + 1)
                                      : D3D11_COMPARISON_ALWAYS;
}

static D3D11_STENCIL_OP stencil_op(uint32_t op)
{
    switch (op) {
    case 0x0000: return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default:     return D3D11_STENCIL_OP_KEEP;
    }
}

/* ---- occlusion (GET_REPORT) --------------------------------------------- */

#define GPU_QUERIES 64
static ID3D11Query *s_q_free[GPU_QUERIES], *s_q_pend[GPU_QUERIES], *s_q_active;
static int s_nq_free, s_nq_pend;

static void zpass_set(int on)
{
    if (on && !s_q_active) {
        if (s_nq_free) {
            s_q_active = s_q_free[--s_nq_free];
        } else {
            D3D11_QUERY_DESC qd = { D3D11_QUERY_OCCLUSION, 0 };
            if (FAILED(ID3D11Device_CreateQuery(s_dev, &qd, &s_q_active)))
                s_q_active = NULL;
        }
        if (s_q_active)
            ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)s_q_active);
    } else if (!on && s_q_active) {
        ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_q_active);
        if (s_nq_pend < GPU_QUERIES)
            s_q_pend[s_nq_pend++] = s_q_active;
        else
            ID3D11Query_Release(s_q_active);
        s_q_active = NULL;
    }
}

uint32_t nv2a_gpu_zpass_collect(void)
{
    uint64_t total = 0;
    int i;
    if (s_on <= 0)
        return 0;
    zpass_set(0);
    for (i = 0; i < s_nq_pend; i++) {
        UINT64 n = 0;
        while (ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)s_q_pend[i],
                                           &n, sizeof n, 0) == S_FALSE)
            ;
        total += n;
        if (s_nq_free < GPU_QUERIES)
            s_q_free[s_nq_free++] = s_q_pend[i];
        else
            ID3D11Query_Release(s_q_pend[i]);
    }
    s_nq_pend = 0;
    total = (uint64_t)((double)total / ((double)s_sx * s_sy)); /* in guest pixels */
    return total > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)total;
}

/* ---- drawing ------------------------------------------------------------ */

/* What the pipeline holds, so a draw sets only what changed.
 *
 * Every draw used to set every piece of state again -- target, viewport,
 * scissor, four textures and samplers, blend, depth, the input stage, both
 * shaders -- and map both constant buffers, the pixel one ~3 KB, with
 * DISCARD. The driver's share of that was 13% of the executor, with most
 * draws changing almost nothing from the one before. Comparing pointers is
 * safe: an object the context has bound is referenced by it, so its address
 * cannot be reused while the cache still names it. bind_forget() is for
 * code that binds anything else (the presenter), and binding a new target
 * forgets the textures, since the runtime unbinds a resource's views from
 * the texture slots when it becomes a target. */
static struct {
    int target, srvs, pipe, blend, dss, vp, sc;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    UINT vp_w, vp_h;
    D3D11_RECT rect;
    ID3D11ShaderResourceView *srv[4];
    ID3D11SamplerState *smp[4];
    ID3D11BlendState *bs;
    float bf[4];
    ID3D11DepthStencilState *ds;
    UINT sref;
    ID3D11PixelShader *ps;
    int gl;                          /* the gloss target is bound as render target 1 (set_target and bind_forget reset it) */
    int vin, ib;                     /* which inputs / indices are bound: 1 the rings, 2 the geometry memory's (0 = unknown) */
} s_bind;
/* The constant buffers' contents: they keep them whatever is bound. */
static int s_vc_ok, s_pc_ok;

static void bind_forget(void)
{
    memset(&s_bind, 0, sizeof s_bind);
}

/* RECOMP_GPU_CHECK_BIND: before a draw, what the context really holds
 * against what s_bind says it does. A difference is state the runtime
 * changed behind the cache, which would draw with the wrong state. */
static void bind_check(void)
{
    static unsigned bad, checks;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11ShaderResourceView *srv[4] = { 0 };
    ID3D11SamplerState *smp[4] = { 0 };
    ID3D11BlendState *bs = NULL;
    ID3D11DepthStencilState *ds = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11RasterizerState *rs = NULL;
    float bf[4];
    UINT mask, ref, nvp = 1, nsc = 1;
    D3D11_VIEWPORT vp;
    D3D11_RECT sc;
    char what[200] = "";
    int i;

    ID3D11DeviceContext_OMGetRenderTargets(s_ctx, 1, &rtv, &dsv);
    if (rtv != s_bind.rtv) strcat(what, " target");
    if (dsv != s_bind.dsv) strcat(what, " depth-target");
    ID3D11DeviceContext_PSGetShaderResources(s_ctx, 0, 4, srv);
    ID3D11DeviceContext_PSGetSamplers(s_ctx, 0, 4, smp);
    for (i = 0; i < 4; i++) {
        if (srv[i] != s_bind.srv[i]) sprintf(what + strlen(what), " tex%d", i);
        if (s_bind.srv[i] && smp[i] != s_bind.smp[i])
            sprintf(what + strlen(what), " sampler%d", i);
    }
    ID3D11DeviceContext_OMGetBlendState(s_ctx, &bs, bf, &mask);
    if (bs != s_bind.bs || memcmp(bf, s_bind.bf, sizeof bf)) strcat(what, " blend");
    ID3D11DeviceContext_OMGetDepthStencilState(s_ctx, &ds, &ref);
    if (ds != s_bind.ds || ref != s_bind.sref) strcat(what, " depth");
    ID3D11DeviceContext_VSGetShader(s_ctx, &vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(s_ctx, &ps, NULL, NULL);
    ID3D11DeviceContext_RSGetState(s_ctx, &rs);
    if (vs != (s_bind.pipe == 2 ? s_vsp_bound : s_vs) || ps != s_bind.ps || rs != s_rs)
        strcat(what, " pipeline");
    ID3D11DeviceContext_RSGetViewports(s_ctx, &nvp, &vp);
    if (nvp != 1 || vp.Width != (float)s_bind.vp_w || vp.Height != (float)s_bind.vp_h)
        strcat(what, " viewport");
    ID3D11DeviceContext_RSGetScissorRects(s_ctx, &nsc, &sc);
    if (nsc != 1 || memcmp(&sc, &s_bind.rect, sizeof sc)) strcat(what, " scissor");
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (dsv) ID3D11DepthStencilView_Release(dsv);
    for (i = 0; i < 4; i++) {
        if (srv[i]) ID3D11ShaderResourceView_Release(srv[i]);
        if (smp[i]) ID3D11SamplerState_Release(smp[i]);
    }
    if (bs) ID3D11BlendState_Release(bs);
    if (ds) ID3D11DepthStencilState_Release(ds);
    if (vs) ID3D11VertexShader_Release(vs);
    if (ps) ID3D11PixelShader_Release(ps);
    if (rs) ID3D11RasterizerState_Release(rs);
    checks++;
    if (what[0] && bad++ < 30)
        fprintf(stderr, "[CHECK-BIND] draw %u:%s\n", checks, what);
    if (checks % 50000 == 0)
        fprintf(stderr, "[CHECK-BIND] %u draws checked, %u differ\n", checks, bad);
}

static void set_target(GpuSurf *s, GpuDepth *z, int camera)
{
    ID3D11DepthStencilView *dsv = z ? z->dsv : NULL;
    if (!s_bind.target || s_bind.rtv != s->rtv || s_bind.dsv != dsv) {
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, dsv);
        s_bind.target = 1;
        s_bind.gl = 0;
        s_bind.rtv = s->rtv;
        s_bind.dsv = dsv;
        s_bind.srvs = 0;
    }
    static int last_camera;
    if (camera != last_camera || !s_bind.vp || s_bind.vp_w != SC_W(s->d.width)*(camera>=5 ? 2 : 1)
        || s_bind.vp_h != SC_H(s->d.height)*(camera ? 2 : 1)) {
        D3D11_VIEWPORT vp;
        vp.TopLeftX = camera==6 || camera==8 ? -(float)SC_W(s->d.width) : 0;
        last_camera = camera;
        vp.TopLeftY = camera==2 || camera>=7 ? -(float)SC_H(s->d.height) : 0;
        vp.Width = (float)SC_W(s->d.width) * (camera>=5 ? 2 : 1);
        vp.Height = (float)SC_H(s->d.height) * (camera ? 2 : 1);
        vp.MinDepth = 0;
        vp.MaxDepth = 1;
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        s_bind.vp = 1;
        s_bind.vp_w = (UINT)vp.Width;
        s_bind.vp_h = (UINT)vp.Height;
    }
}

static void fill_in(PSConsts *c, int i, const Nv2aRcIn *in)
{
    c->inreg[i][0] = in->reg;
    c->inreg[i][1] = in->rep;
    c->inmap[i][0] = in->lo < -1e30f ? -1e30f : in->lo;
    c->inmap[i][1] = in->hi > 1e30f ? 1e30f : in->hi;
    c->inmap[i][2] = in->s;
    c->inmap[i][3] = in->b;
}

/* RECOMP_GPU_PROF=1: cycles per draw in each stage of draw_common, printed
 * with the RECOMP_GPU_STATS line. */
#include <intrin.h>
static int s_prof_on = -1;
static uint64_t s_prof[12], s_prof_t, s_prof_draws;
static const char *const s_prof_name[12] = {
    "target", "vin", "consts", "ib", "vsc", "pcbuild",
    "tex", "ps", "blend+ds", "pipe", "draw", "tail" };
#define PROF_MARK(k) do { if (s_prof_on > 0) { uint64_t _t = __rdtsc(); \
    s_prof[k] += _t - s_prof_t; s_prof_t = _t; } } while (0)

static void prof_report(void)
{
    int k;
    if (s_prof_on <= 0 || !s_prof_draws)
        return;
    fprintf(stderr, "[GPU-PROF] cycles/draw over %llu draws:",
            (unsigned long long)s_prof_draws);
    for (k = 0; k < 12; k++)
        fprintf(stderr, " %s %llu", s_prof_name[k],
                (unsigned long long)(s_prof[k] / s_prof_draws));
    fprintf(stderr, "\n");
    memset(s_prof, 0, sizeof s_prof);
    s_prof_draws = 0;
}

/* Ctrl+F12 report frame (the "black ground" hunt): one line per draw saying what it was drawn with --
 * each texture stage's decode and its average colour (a texture decoded from zeros shows as 00000000),
 * whether the combiner's own compiled shader or the generic one ran, and non-finite numbers in the
 * vertex constants and inputs. A player sends play_log.txt; the black draws are the ones with a dark
 * stage, a NaN, or a compiled shader where the generic one is right. Only runs in a traced frame. */
static const char *pss_peek(const PSConsts *pc, uint64_t *hout)
{
    uint32_t k[PSS_KEY_MAX], n, i;
    uint64_t h;

    *hout = 0;
    if (s_pss_on <= 0)
        return "off";
    n = pss_key(pc, k);
    h = pss_hash(k, n);
    *hout = h;
    for (i = 0; i < PSS_SLOTS; i++) {
        const PsSpec *c = &s_pss[(h + i) & (PSS_SLOTS - 1)];
        if (!c->key)
            return "new";
        if (c->hash == h && c->nkey == n && !memcmp(c->key, k, n * 4))
            return c->state == 2 ? "ready" : c->state == 3 ? "failed" : "queued";
    }
    return "full";
}

static void diag_tex(const Nv2aGpuTexture *t, int i)
{
    if (!t->valid && !t->from_surface) {
        fprintf(stderr, " | t%d off", i);
        return;
    }
    if (t->from_surface) {
        fprintf(stderr, " | t%d surface %08X %ux%u", i, t->surf_va, t->surf_w, t->surf_h);
        return;
    }
    {
        uint32_t w = t->lv_w ? t->lv_w[0] : 0, h = t->lv_h ? t->lv_h[0] : 0, n = w * h, step, k, cnt = 0, zero = 0;
        uint64_t r = 0, g = 0, b = 0, a = 0;
        const GpuTex *g2 = t->slot < GPU_TEX_SLOTS ? &s_tex[t->slot] : NULL;
        if (t->argb && n) {
            step = n / 512u ? n / 512u : 1u;
            for (k = 0; k < n; k += step) {
                uint32_t p = t->argb[(t->lv_off ? t->lv_off[0] : 0) + k];
                r += (p >> 16) & 255u; g += (p >> 8) & 255u; b += p & 255u; a += p >> 24;
                if (!(p & 0x00FFFFFFu))
                    zero++;
                cnt++;
            }
        }
        if (cnt)
            fprintf(stderr, " | t%d slot %u ver %u %ux%u lv %u avg %02X%02X%02X%02X black %u%% gpu %s",
                    i, t->slot, t->version, w, h, t->levels, (unsigned)(a / cnt), (unsigned)(r / cnt),
                    (unsigned)(g / cnt), (unsigned)(b / cnt), zero * 100u / cnt,
                    g2 && g2->srv ? "ok" : "NONE");
        else
            fprintf(stderr, " | t%d slot %u ver %u %ux%u NO-PIXELS gpu %s", i, t->slot, t->version, w, h,
                    g2 && g2->srv ? "ok" : "NONE");
    }
}

static void draw_diag(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const PSConsts *pc,
                      const Nv2aGpuVertex *v, uint32_t nverts, uint32_t nidx, uint32_t sw, uint32_t sh)
{
    static uint32_t n;
    uint64_t h;
    const char *state = pss_peek(pc, &h);
    int i;

    fprintf(stderr, "[BDIAG] #%u %s into %ux%u n %u idx %u | rc %u prog_ver %u | ps %s %s %016llX | blend %u %X/%X | z %u/%u",
            n++, pg ? "PRG" : "FIX", sw, sh, nverts, nidx, (unsigned)pc->misc[0], st->prog_ver,
            s_bind.ps == s_ps ? "generic" : "compiled", state, (unsigned long long)h,
            st->rs.blend_enable, st->rs.blend_src, st->rs.blend_dst, st->rs.depth_test_enable, st->rs.depth_write);
    for (i = 0; i < 4; i++)
        diag_tex(&st->tex[i], i);
    if (pg) {
        uint32_t k, bad_c = 0, bad_v = 0, nv = nverts * pg->nused;
        const float *c = &pg->consts[0][0], *in = &pg->vin[0][0];
        for (k = 0; k < 192u * 4u; k++)
            if ((((const uint32_t *)c)[k] & 0x7F800000u) == 0x7F800000u)
                bad_c++;
        for (k = 0; k < nv * 4u && k < 16384u; k++)
            if ((((const uint32_t *)in)[k] & 0x7F800000u) == 0x7F800000u)
                bad_v++;
        fprintf(stderr, " | cver %u nins %u nonfinite c %u v %u", pg->const_version, pg->nins, bad_c, bad_v);
        if (pg->slot[3] < pg->nused && nverts) {
            float sum[4] = {0, 0, 0, 0};
            uint32_t m = nverts < 32u ? nverts : 32u;
            for (k = 0; k < m; k++)
                for (i = 0; i < 4; i++)
                    sum[i] += pg->vin[k * pg->nused + pg->slot[3]][i];
            fprintf(stderr, " | v3 avg %.2f %.2f %.2f %.2f", sum[0] / m, sum[1] / m, sum[2] / m, sum[3] / m);
        }
    } else if (v && nverts) {
        fprintf(stderr, " | d0 %.2f %.2f %.2f %.2f", v[0].d0[0], v[0].d0[1], v[0].d0[2], v[0].d0[3]);
    }
    fputc('\n', stderr);
}

/* Counters for the head of a report frame (nv2a_pb_exec.c's frame_trace_flip). */
void nv2a_gpu_diag_header(void)
{
    uint32_t i, ready = 0, queued = 0, failed = 0, tex = 0;
    for (i = 0; i < PSS_SLOTS; i++) {
        if (!s_pss[i].key)
            continue;
        if (s_pss[i].state == 2) ready++;
        else if (s_pss[i].state == 3) failed++;
        else queued++;
    }
    for (i = 0; i < GPU_TEX_SLOTS; i++)
        if (s_tex[i].srv)
            tex++;
    fprintf(stderr, "[BDIAG] gpu: compiled shaders ready %u queued %u failed %u | gpu textures live %u created %u | draws %u\n",
            ready, queued, failed, tex, (unsigned)s_st.textures, (unsigned)s_st.draws);
}

/* ---- AMBIENT OCCLUSION ------------------------------------------------------------------------------------------------------------
 * Screen-space AO on the game's own depth buffer (the typeless plane made in depth_get). It runs ONCE a frame, between the world
 * and the first-person weapon / HUD: the executor reaches the weapon pass's begin marker (nv2a_gpu_ao_pass) or, with no weapon
 * pass that frame, the first HUD draw (draw_common). Three small passes:
 *   1. half resolution: for each pixel the view-space position and normal come from the depth (the view's half angles from
 *      nv2a_gpu_world_view, the depth -> view depth mapping w = B / (d - A) from the camera's projection matrix, nv2a_gpu_ao_proj),
 *      N hemisphere samples around it, occluded when the depth buffer holds something nearer than the sample -> (ao, view depth).
 *   2. a depth-aware 4x4 blur (the sample rotation repeats every 4x4 pixels, so the blur removes it exactly).
 *   3. full resolution: bilateral upsample, multiplied over the scene (blend dst * src), sky untouched.
 * The scene's colour is never read, no copy is made. Off by default; RECOMP_AO_DEBUG=1 shows the AO alone, =2 the depth bands. */
volatile int g_gpu_ao = 2;                       /* 0 Off, 1 Low, 2 Medium, 3 High */
volatile int g_gpu_cs = 0;                       /* contact shadows: 0 Off, 1 Low, 2 Medium, 3 High. A short ray march from every pixel toward the light, inside the AO raw pass */
volatile int g_gpu_spec = 0;                     /* sun shine on the ground and walls: 0 Off, 1 Low, 2 Medium, 3 High. Blinn-Phong + Fresnel from the depth normal, in the AO raw pass, added through the composite */
volatile int g_gpu_sky_nomoon = 0;               /* set per level (recomp_settings.c, from the level folder): the level's own sky already has a moon, ours is left out */
volatile int g_gpu_planes = 2;                  /* sky planes: 0 Off, 1 Few, 2 Normal, 3 Many (mygame planes.c); needs the sky pass's depth test and brightness, which run even when the sky itself is Off */
volatile int g_gpu_sky = 0;                     /* sky: 0 Off, 1 Clouds + moon + stars, 2 the same with a heavier cloud cover. A last pass over the pixels the depth buffer says are sky (see pssky) */
volatile int g_gpu_xl = 2;                       /* explosion light: 0 Off, 1 Low, 2 Normal, 3 High (strength 0.6 / 1 / 1.6) */
volatile int g_gpu_mb = 0;                     /* motion blur: 0 Off, 1..4 Low..Extra. Camera TURNS only (walking stays sharp), sharp in the middle of the screen; the weapon and HUD are drawn after, so they stay sharp */
volatile int g_gpu_filter = 0;                   /* screen filter: 0 Off, 1 35mm, 2 16mm, 3 1940 newsreel, 4 bleach bypass, 5 steel blue, 6 vignette, 7 chromatic aberration */
volatile int g_gpu_filter_str = 1;               /* 0 Low, 1 Medium, 2 High */
extern uint32_t *sky_load(const char *name, uint32_t *w, uint32_t *h);   /* icon_swap.c: <mods>\sky\<name>.png, straight 0xAARRGGBB */
/* The GLOSS TARGET (an old name: it holds smoothness = 1 - rough, and metallic): the world draws whose texture has a rough or metallic map write, besides the picture, (smoothness, view depth) here
 * through a second render target (their pixel shader's SV_Target1). The shine pass trusts a pixel only where the stored depth matches
 * the depth buffer, so a later draw over it (a prop, a decal without a map) falls back to the default shine. Same size as the scene
 * target; cleared when the shine pass has used it. */
static ID3D11Texture2D *s_gl_tex;
static ID3D11RenderTargetView *s_gl_rtv;
static ID3D11ShaderResourceView *s_gl_srv;
static UINT s_gl_w, s_gl_h;
static uint32_t s_gl_why[4];                           /* draws: all / world-marked / on the scene target / shader specialising on */
static uint32_t s_gl_draws, s_gl_pend;                /* [GLOSS] diagnostics: draws that wrote it, draws whose shader was still compiling */
static int gloss_target(UINT w, UINT h)
{
    D3D11_TEXTURE2D_DESC td;
    static const float zero[4] = { 0, 0, 0, 0 };
    if (s_gl_tex && s_gl_w == w && s_gl_h == h)
        return 1;
    if (s_gl_srv) ID3D11ShaderResourceView_Release(s_gl_srv);
    if (s_gl_rtv) ID3D11RenderTargetView_Release(s_gl_rtv);
    if (s_gl_tex) ID3D11Texture2D_Release(s_gl_tex);
    s_gl_srv = NULL; s_gl_rtv = NULL; s_gl_tex = NULL; s_gl_w = s_gl_h = 0;
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;      /* red gloss, green view depth, blue metallic (alpha only steers the draw's blend) */
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_gl_tex))
        || FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_gl_tex, NULL, &s_gl_rtv))
        || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_gl_tex, NULL, &s_gl_srv))) {
        if (s_gl_srv) ID3D11ShaderResourceView_Release(s_gl_srv);
        if (s_gl_rtv) ID3D11RenderTargetView_Release(s_gl_rtv);
        if (s_gl_tex) ID3D11Texture2D_Release(s_gl_tex);
        s_gl_srv = NULL; s_gl_rtv = NULL; s_gl_tex = NULL;
        return 0;
    }
    s_gl_w = w; s_gl_h = h;
    ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_gl_rtv, zero);
    return 1;
}
static float s_wpn_ldir[3], s_wpn_lint;        /* the weapon lighting's light (defined with its block below): view space, x right, y up; read here for the shadow direction */
/* The contact shadows' light lives in the WORLD (Z up), so it stays put when the camera turns: nv2a_gpu_cs_cam (every world view
 * update, from the game side) gives the camera's rotation, turns the light into view space for the shader, and lets the light
 * follow what the picture shows (the weapon lighting's estimate, turned into world space) very slowly, only when that estimate is
 * strong (a clearly one-sided picture: the sun or a big lamp in view). */
static float s_cs_world[3] = { 0.30f, 0.20f, 0.93f };   /* toward the light, world; the default is high in the sky */
static float s_cs_view[3] = { 0.3f, 0.93f, 0.2f };      /* the same in view space (x right, y up, z forward) */
static float s_cs_R[3][3] = { { 1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } };   /* the camera rotation: row = world axis, columns = camera right / up / forward (the last one seen) */
static float s_cs_eye[3];                                /* the camera's world position */
void nv2a_gpu_cs_cam(const float *m)                   /* m: params + 0xD0, rows of four floats: row = world axis, columns 0 / 1 / 2 = camera right / up / forward */
{
    float R[3][3], w[3], n;
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            R[i][j] = m[i * 4 + j];
    n = fabsf(R[0][2]) + fabsf(R[1][2]) + fabsf(R[2][2]);
    if (!(n > 0.5f && n < 2.0f))                       /* not a rotation: keep the last light */
        return;
    if (s_wpn_lint > 0.45f && (g_gpu_cs > 0 || g_gpu_spec > 0)) {
        float vx = s_wpn_ldir[0], vy = s_wpn_ldir[1] > 0.0f ? s_wpn_ldir[1] : 0.0f, vz = 0.7f;
        n = sqrtf(vx * vx + vy * vy + vz * vz);
        vx /= n; vy /= n; vz /= n;
        for (i = 0; i < 3; i++)
            w[i] = vx * R[i][0] + vy * R[i][1] + vz * R[i][2];
        for (i = 0; i < 3; i++)
            s_cs_world[i] += 0.004f * (w[i] - s_cs_world[i]);
        if (s_cs_world[2] < 0.6f) s_cs_world[2] = 0.6f;      /* lights are mostly overhead */
        n = sqrtf(s_cs_world[0] * s_cs_world[0] + s_cs_world[1] * s_cs_world[1] + s_cs_world[2] * s_cs_world[2]);
        for (i = 0; i < 3; i++)
            s_cs_world[i] /= n;
    }
    for (j = 0; j < 3; j++)
        s_cs_view[j] = s_cs_world[0] * R[0][j] + s_cs_world[1] * R[1][j] + s_cs_world[2] * R[2][j];
    memcpy(s_cs_R, R, sizeof s_cs_R);
}
/* The camera's world position (params + 0x60: the eye, in the same world axes as the rotation's rows) and, as a check, the view-space
 * translation of the matrix (params + 0x100: eye = -R * t). Only the wet world needs them (ripples stay where they are on the ground). */
void nv2a_gpu_cs_pos(const float *eye, const float *t)
{
    static unsigned n;
    float e2[3];
    int i;
    for (i = 0; i < 3; i++)
        e2[i] = -(s_cs_R[i][0] * t[0] + s_cs_R[i][1] * t[1] + s_cs_R[i][2] * t[2]);
    if (eye[0] - eye[0] == 0.0f && eye[1] - eye[1] == 0.0f && eye[2] - eye[2] == 0.0f)
        memcpy(s_cs_eye, eye, sizeof s_cs_eye);
    if (nv2a_gpu_wet_on() && (n++ % 600u) == 0)
        fprintf(stderr, "[WET] camera world position: params+0x60 %.2f %.2f %.2f | from the matrix %.2f %.2f %.2f (they should agree)\n",
                (double)eye[0], (double)eye[1], (double)eye[2], (double)e2[0], (double)e2[1], (double)e2[2]);
}
/* EXPLOSION LIGHT. The game side (recomp_manual.c, game_fx_placed) reports every explosion emitter it sees; each becomes a warm light for about
 * a second (sharp flash, fast fade). The light is a point in the world; psxl (one of the AO passes' shaders, added over the finished world, before the
 * sky) lights every pixel within its radius from the depth buffer's own normal, scaled by the colour the scene already has there, and a short ray march
 * toward the light keeps walls between the pixel and the fire dark. No light alive = no pass, no cost. Muzzle flashes use the same call. */
#define XL_MAX 4
typedef struct { volatile int on; float pos[3], col[3], radius, life, peak; ULONGLONG t0; volatile int anchor; } XlLight;
static XlLight s_xl[XL_MAX];
typedef struct { float cnt[4]; float pos[XL_MAX][4]; float col[XL_MAX][4]; float posq[XL_MAX][4]; float up[4]; } XlCB;
static ID3D11Buffer *s_xl_cb;
static uint32_t s_xl_ran, s_xl_added, s_xl_dups;
int nv2a_gpu_xl_active(void)
{
    ULONGLONG now;
    int i;
    if (g_gpu_xl <= 0)
        return 0;
    now = GetTickCount64();
    for (i = 0; i < XL_MAX; i++)
        if (s_xl[i].on) {
            if ((float)(now - s_xl[i].t0) * 0.001f > s_xl[i].life)
                s_xl[i].on = 0;
            else
                return 1;
        }
    return 0;
}
/* pos = where the light is, in the game's world (the same axes as the camera rotation's rows); colour rgb, radius m, life s, peak strength. The light is
 * lifted a little at draw time (RECOMP_XLIGHT_LIFT, default 0.8 m) so the floor round it is lit from above, not edge-on. */
/* Mark the live light nearest to pos (within 3 m) as one whose disc may be re-anchored to the depth under it (thrown grenades lying on the floor);
 * scripted blasts keep the plain light point, since something in front of them would pull an anchored disc toward the camera. */
void nv2a_gpu_xl_anchor(const float *pos)
{
    int i;
    for (i = 0; i < XL_MAX; i++)
        if (s_xl[i].on) {
            float dx = s_xl[i].pos[0] - pos[0], dy = s_xl[i].pos[1] - pos[1], dz = s_xl[i].pos[2] - pos[2];
            if (dx * dx + dy * dy + dz * dz < 9.0f)
                s_xl[i].anchor = 1;
        }
}
void nv2a_gpu_xl_add(const float *pos, float r, float g, float b, float radius, float life, float peak)
{
    ULONGLONG now = GetTickCount64();
    int i, slot = -1;
    float p[3];
    if (g_gpu_xl <= 0)
        return;
    for (i = 0; i < 3; i++)
        p[i] = pos[i];
    for (i = 0; i < XL_MAX; i++) {
        if (s_xl[i].on) {
            float dx = s_xl[i].pos[0] - p[0], dy = s_xl[i].pos[1] - p[1], dz = s_xl[i].pos[2] - p[2];
            if ((float)(now - s_xl[i].t0) < 800.0f && dx * dx + dy * dy + dz * dz < 9.0f) {   /* one explosion makes several emitters (fire, smoke, debris) */
                s_xl_dups++;
                return;
            }
        }
    }
    for (i = 0; i < XL_MAX; i++) {                    /* a free slot, else the oldest light */
        if (!s_xl[i].on) { slot = i; break; }
        if (slot < 0 || s_xl[i].t0 < s_xl[slot].t0)
            slot = i;
    }
    if (slot < 0)
        return;
    s_xl[slot].on = 0;
    memcpy(s_xl[slot].pos, p, sizeof p);
    s_xl[slot].col[0] = r; s_xl[slot].col[1] = g; s_xl[slot].col[2] = b;
    s_xl[slot].radius = radius; s_xl[slot].life = life; s_xl[slot].peak = peak;
    s_xl[slot].t0 = now;
    s_xl[slot].anchor = 0;
    s_xl[slot].on = 1;
    s_xl_added++;
}
static float s_ao_A, s_ao_B;                     /* the stored depth d = A + B / w (w the view depth) */
static uint32_t s_ao_pframe;                     /* the frame the projection was read (0 = never) */
static GpuSurf *s_ao_s;                          /* the scene target and its depth, seen by the last world draw */
static GpuDepth *s_ao_z;
static ID3D11Texture2D *s_ao_key_tex;
static uint32_t s_ao_skip[6];                    /* [AO] diagnostics: why a frame had no AO (off / no projection / no view / few draws / no depth view / no target) */
static uint32_t s_ao_by[3];                      /* ... and how it was triggered: weapon marker, HUD draw */
static int s_ao_state;                           /* 0 not made, 1 ready, -1 failed */
static ID3D11VertexShader *s_ao_vs;
static ID3D11PixelShader *s_ao_ps[9];            /* raw, blur, composite, shine, sky, sky brightness, motion blur, explosions, sun */
static ID3D11Texture2D *s_sky_yt[2];             /* the sky's smoothed brightness: two 1x1 targets, read and written in turn */
static ID3D11RenderTargetView *s_sky_yr[2];
static ID3D11ShaderResourceView *s_sky_ys[2];
static int s_sky_yi;
static uint32_t s_sky_ran, s_sky_try, s_sky_why[4];  /* [AODIAG]: frames the sky pass ran / frames ao_run reached it / by trigger (weapon marker, HUD draw, depth clear) */
static ID3D11BlendState *s_ao_bs_over;           /* premultiplied over: the sky pass */
static ID3D11SamplerState *s_sky_smp;
static ID3D11ShaderResourceView *s_sky_srv[3];   /* clouds, stars, moon (a 1x1 clear one where the file is missing) */
static int s_sky_state;                          /* 0 not made, 1 ready, -1 failed */
static ID3D11Buffer *s_ao_cb;
static ID3D11BlendState *s_ao_bs_mul, *s_ao_bs_mul2, *s_ao_bs_off;
/* NO-SHADE MARK: a draw that paints colour but writes no depth (a pickup's floating icon, glass, smoke) leaves the wall or floor behind it in the
 * depth plane, so the AO / contact shadow / shine composite would draw that surface's creases and shadows over the icon. Those draws also write
 * 0x80 into the stencil; the composite passes skip every pixel carrying it. The depth clear (or the end of the AO run) wipes the mark. */
#define AO_NOSHADE_BIT 0x80u
static uint32_t s_ao_marked;                       /* marked draws since the stencil was last wiped */
static unsigned s_gib_in;                          /* GIBS (nv2a_gib.inc): the frame whose chunks were drawn in the stream and sit in the live depth (stencil 0x20 / 0x80) until gib_strip puts the world's depth back */
static unsigned s_gib_dbg[4];
/* GIBS depth diagnostics of one frame: is the picture drawn in several depth ranges (clears, projections, viewport z)? */
static struct { uint32_t frame; int nclr; uint32_t draws[4]; int picked; int nproj; float pa[3], pb[3]; int nvp; float vz[4][2]; } s_gdg;
static void gdg_frame(void)
{
    if (s_gdg.frame != s_frame) {
        memset(&s_gdg, 0, sizeof s_gdg);
        s_gdg.frame = s_frame;
    }
}                      /* GIBS debug: soldier body draws with / without depth write, prop draws with / without (before the world's depth clear) */
/* FRAME TRACE (diagnostic, no effect on the picture): the real order of one frame's draws on the scene target, run-length coded, written to the log
 * (4 frames, 4 s apart, only while a gib exists). Kinds: 0 a draw, 1 a depth clear, 2 an AO / sky run (low byte = why), 3 the gibs drawn.
 * A draw's code: nins | nused << 8 | flags << 12 (1 depth test, 2 depth write, 4 blend, 8 stencil, 0x10 colour write, 0x20 weapon pass, 0x40 no program) | size << 20
 * (0 up to 8 vertices, 1 up to 300, 2 more) | depth func << 24 (1 less, 2 lequal, 3 equal, 4 always, 5 greater, 6 other). */
static struct { int on; uint32_t frame, dumped, ndraw; DWORD last; int n; uint32_t code[1500]; uint16_t run[1500]; } s_gtr;
static void gtr_add(uint32_t code)
{
    if (s_gtr.n && s_gtr.code[s_gtr.n - 1] == code && s_gtr.run[s_gtr.n - 1] < 60000u) {
        s_gtr.run[s_gtr.n - 1]++;
    } else if (s_gtr.n < 1500) {
        s_gtr.code[s_gtr.n] = code;
        s_gtr.run[s_gtr.n++] = 1;
    }
}
static void gtr_event(uint32_t kind, uint32_t arg)
{
    if (s_gtr.on)
        gtr_add(0x80000000u | (kind << 24) | arg);
}
static void gtr_draw(uint32_t nins, uint32_t nused, uint32_t flags, uint32_t nverts, uint32_t func)
{
    uint32_t f = func == 0x201 ? 1u : func == 0x203 ? 2u : func == 0x202 ? 3u : func == 0x207 ? 4u : (func == 0x204 || func == 0x206) ? 5u : 6u;
    if (s_gtr.frame != s_frame) {
        s_gtr.frame = s_frame;
        s_gtr.on = 0;
        if (s_gtr.dumped < 4u && gib_any() && GetTickCount() - s_gtr.last > 4000u) {
            s_gtr.on = 1;
            s_gtr.n = 0;
            s_gtr.ndraw = 0;
            s_gtr.last = GetTickCount();
        }
    }
    if (!s_gtr.on)
        return;
    s_gtr.ndraw++;
    gtr_add((nins & 0xFFu) | ((nused & 0xFu) << 8) | (flags << 12) | ((nverts <= 8u ? 0u : nverts <= 300u ? 1u : 2u) << 20) | (f << 24));
}
static void gtr_dump(int pieces)
{
    char line[900];
    int i, k = 0, len = 0;
    uint32_t nowrite_opaque = 0, draws = 0;
    if (!s_gtr.on)
        return;
    s_gtr.on = 0;
    s_gtr.dumped++;
    for (i = 0; i < s_gtr.n; i++)
        if (!(s_gtr.code[i] & 0x80000000u)) {
            uint32_t fl = (s_gtr.code[i] >> 12) & 0xFFu;
            draws += s_gtr.run[i];
            if ((fl & 1u) && !(fl & 2u) && !(fl & 4u) && (fl & 0x10u) && !(fl & 0x20u))
                nowrite_opaque += s_gtr.run[i];
        }
    fprintf(stderr, "[GTR] #%u frame %u: %u draws on the scene in %d runs, %u of them depth-tested + opaque + colour but NO depth write (%d gib pieces). key: x<count> nins/nused [T test, W write, B blend, S stencil, C colour, P weapon pass, N no program] size(q<=8 m<=300 L) func\n",
            (unsigned)s_gtr.dumped, (unsigned)s_frame, (unsigned)draws, s_gtr.n, (unsigned)nowrite_opaque, pieces);
    line[0] = 0;
    for (i = 0; i < s_gtr.n; i++) {
        uint32_t c = s_gtr.code[i];
        char t[96];
        static const char *fn[] = { "?", "<", "<=", "=", "any", ">", "other" };
        if (c & 0x80000000u) {
            uint32_t kind = (c >> 24) & 0x7Fu, arg = c & 0xFFFFu;
            snprintf(t, sizeof t, " | %s%u |", kind == 1 ? "DEPTH-CLEAR " : kind == 2 ? "AO/SKY-RUN why=" : kind == 4 ? "STRIP " : arg ? "GIBS-IN-STREAM " : "GIBS-DRAWN ", (unsigned)(kind == 2 ? arg : 0u));
        } else {
            uint32_t fl = (c >> 12) & 0xFFu;
            snprintf(t, sizeof t, " x%u %u/%u[%c%c%c%c%c%c%c]%c%s", (unsigned)s_gtr.run[i], (unsigned)(c & 0xFFu), (unsigned)((c >> 8) & 0xFu),
                     (fl & 1) ? 'T' : '-', (fl & 2) ? 'W' : '-', (fl & 4) ? 'B' : '-', (fl & 8) ? 'S' : '-', (fl & 0x10) ? 'C' : '-',
                     (fl & 0x20) ? 'P' : '-', (fl & 0x40) ? 'N' : '-', "qmL"[(c >> 20) & 3u], fn[(c >> 24) & 7u]);
        }
        len = (int)strlen(line);
        if (len + (int)strlen(t) >= (int)sizeof line - 2) {
            fprintf(stderr, "[GTR]%s\n", line);
            line[0] = 0;
            len = 0;
            k++;
        }
        strcat(line, t);
    }
    if (line[0])
        fprintf(stderr, "[GTR]%s\n", line);
}
/* a blood pool or a wall patch is alive (asked once a frame: draw_common asks for every draw, and both answers take a lock) */
static int blood_fx_floor_wall(void)
{
    static uint32_t fr;
    static int v;
    if (fr != s_frame) {
        fr = s_frame;
        v = blood_pool_any() || blood_flow_any();
    }
    return v;
}
static ID3D11DepthStencilState *s_ao_dss_skip;     /* composite state: no depth, stencil test "bit not set" */
static ID3D11Texture2D *s_ao_tex[2];
static ID3D11RenderTargetView *s_ao_rtv[2];
static ID3D11ShaderResourceView *s_ao_srv[2];
static UINT s_ao_w2, s_ao_h2;

typedef struct { float p0[4], p1[4], p2[4], p3[4], p4[4], p5[4], p6[4], p7[4], p8[4], p9[4], p10[4], p11[4], p12[4], p13[4], p14[4], p15[4];
    float cone[6][4]; /* two local contact shadow candidates, three vectors each */
    float caster[4][4]; /* foot position relative to eye, approximate height */
    float solar[4]; /* world-space direction, 1 cool or 2 desert */
} AoCB;
static float s_cast_root[16][3];
static unsigned s_cast_count, s_cast_frame;
static void wr_track_root(const Nv2aGpuProgram *pg)
{
    const float (*c)[4]=pg->consts;
    if(!c || c[171][3]!=1 || fabsf(c[170][2]-1)>.001f ||
       fabsf(c[168][2])>.001f || fabsf(c[169][2])>.001f) return;
    float p[3]={c[168][3],c[169][3],c[170][3]};
    float dx=p[0]-s_cs_eye[0],dy=p[1]-s_cs_eye[1],dz=p[2]-s_cs_eye[2];
    if(!(dx*dx+dy*dy+dz*dz<225)) return;
    if(s_cast_frame!=s_frame){s_cast_frame=s_frame;s_cast_count=0;}
    for(unsigned i=0;i<s_cast_count;i++)
        if(fabsf(p[0]-s_cast_root[i][0])+fabsf(p[1]-s_cast_root[i][1])+fabsf(p[2]-s_cast_root[i][2])<.2f) return;
    if(s_cast_count<16) memcpy(s_cast_root[s_cast_count++],p,sizeof p);
}
static void wr_contact_candidates(AoCB *cb);
static void wr_sky_sun(AoCB *cb);
static float chr_wet(void);                      /* the weapon's wetness times the Weapon rain setting (defined with the weapon's state) */
static double s_wpn_now_s;

static const char k_ao_hlsl[] =
"cbuffer AOC : register(b1) {\n"
"  float4 p0;   /* A, B, tan half angle across, tan half angle down */\n"
"  float4 p1;   /* radius (m), strength, fade distance (m), debug */\n"
"  float4 p2;   /* full width, full height, half width, half height */\n"
"  float4 p3;   /* samples, shine strength (0 = off), shine power, shine fade distance (m) */\n"
"  float4 p4;   /* contact shadows: direction toward the light (view space xyz), steps (0 = off) */\n"
"  float4 p5;   /* contact shadows: reach (m), strength, thickness (m) */\n"
"  float4 p6;   /* wet world: the camera rotation's world X row (= the world X axis in view space x, y, z), w the camera's world X */\n"
"  float4 p7;   /* ... the world Y row, w the camera's world Y */\n"
"  float4 p8;   /* ... the world Z row (= up in view space), w the camera's world Z */\n"
"  float4 p9;   /* wetness (0 = off), how much it darkens, sky brightness the wet glaze mirrors, seconds */\n"
"  float4 p10;  /* sky: seconds, night override (-1 = from the picture's own sky, 0 day, 1 night), overcast (rain), cloud cover 0..1 */\n"
"  float4 p11;  /* sky: the moon's direction in the world (xyz), the moon's radius (tangent of its angle) */\n"
"  float4 p12;  /* motion blur: the PREVIOUS frame's camera, world X row, w its world X */\n"
"  float4 p13;  /* ... world Y row, w its world Y */\n"
"  float4 p14;  /* ... world Z row, w its world Z */\n"
"  float4 p15;  /* shutter / frame time (blur length factor), longest blur in pixels, samples, w pixels of turn left sharp */\n"
"  float4 cone[6];\n"
"  float4 caster[4];\n"
"  float4 solar;\n"
"};\n"
"float rh(float2 p) { float3 q = frac(float3(p.x, p.y, p.x) * 0.1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }\n"
"Texture2D<float> zt : register(t0);\n"
"Texture2D<float4> at : register(t1);\n"
"void vs(uint id : SV_VertexID, out float4 p : SV_Position) {\n"
"  float2 q = float2((id << 1) & 2, id & 2);\n"
"  p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1);\n"
"}\n"
"float lin(float d) {                      /* view depth in metres, 1e4 = nothing drawn there (sky) */\n"
"  float e = d - p0.x;\n"
"  return (d >= 0.99999 || e >= -1e-7) ? 1e4 : p0.y / e;\n"
"}\n"
"float3 vpos(int2 q, float w) {\n"
"  float2 uv = (float2(q) + 0.5) / p2.xy;\n"
"  return float3((uv.x * 2.0 - 1.0) * p0.z * w, (1.0 - uv.y * 2.0) * p0.w * w, w);\n"
"}\n"
"float wat(int2 q) {\n"
"  q = clamp(q, int2(0, 0), int2(p2.xy) - 1);\n"
"  return lin(zt.Load(int3(q, 0)));\n"
"}\n"
"static const float bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };\n"
"float4 psraw(float4 sp : SV_Position) : SV_Target {\n"
"  int2 hq = int2(sp.xy);\n"
"  int2 q = hq * 2;\n"
"  float w = wat(q);\n"
"  if (w > 5000.0) return float4(1.0, 1e4, 0.0, 0.0);\n"
"  float3 P = vpos(q, w);\n"
"  float wl = wat(q + int2(-1, 0)), wr = wat(q + int2(1, 0)), wu = wat(q + int2(0, -1)), wd = wat(q + int2(0, 1));\n"
"  float3 dx = abs(wr - w) < abs(wl - w) ? vpos(q + int2(1, 0), wr) - P : P - vpos(q + int2(-1, 0), wl);\n"
"  float3 dy = abs(wd - w) < abs(wu - w) ? vpos(q + int2(0, 1), wd) - P : P - vpos(q + int2(0, -1), wu);\n"
"  float3 N = cross(dx, dy);\n"
"  float nl = length(N);\n"
"  if (nl < 1e-8) return float4(1.0, w, 0.0, 0.0);\n"
"  N /= nl;\n"
"  if (dot(N, P) > 0.0) N = -N;\n"
"  float ang = (bayer[(hq.x & 3) + (hq.y & 3) * 4] + 0.5) / 16.0 * 6.2831853;\n"
"  float3 rv = float3(cos(ang), sin(ang), 0.0);\n"
"  float3 T = rv - N * dot(rv, N);\n"
"  float tl = length(T);\n"
"  T = tl > 1e-3 ? T / tl : float3(0.0, 1.0, 0.0);\n"
"  float3 B = cross(N, T);\n"
"  float R = p1.x, occ = 0.0;\n"
"  int n = (int)p3.x;\n"
"  float bias = 0.02 + 0.002 * w;\n"
"  [loop] for (int i = 0; i < n; i++) {\n"
"    float fi = (i + 0.5) / n;\n"
"    float z = 0.15 + 0.85 * (1.0 - fi);\n"
"    float r = sqrt(1.0 - z * z), phi = i * 2.3999632;\n"
"    float h = frac(i * 0.6180339 + 0.17);\n"
"    float s = 0.2 + 0.8 * h * h;\n"
"    float3 S = P + (T * (r * cos(phi)) + B * (r * sin(phi)) + N * z) * (R * s);\n"
"    if (S.z < 0.05) continue;\n"
"    float2 suv = float2(S.x / (S.z * p0.z) * 0.5 + 0.5, 0.5 - S.y / (S.z * p0.w) * 0.5);\n"
"    if (suv.x < 0.0 || suv.y < 0.0 || suv.x >= 1.0 || suv.y >= 1.0) continue;\n"
"    float ws = wat(int2(suv * p2.xy));\n"
"    if (S.z - ws > bias)\n"
"      occ += smoothstep(0.0, 1.0, R / max(abs(P.z - ws), 0.001));\n"
"  }\n"
"  float ao = saturate(1.0 - p1.y * occ / max(n, 1));\n"
"  if (p4.w > 0.5) {   /* contact shadow: march from the surface toward the light; something nearer than the ray (but not far in front: thin things only) blocks it */\n"
"    float3 L = p4.xyz;\n"
"    float localWeight = 0.0, lightDistance = 2.2;\n"
"    float3 lampSum=0; float lampWeight=0;\n"
"    [branch] if (cone[0].w > 0) {\n"
"      float3 localDir = 0;\n"
"      [unroll] for (int j=0;j<6;j+=3) {\n"
"        if (cone[j].w<=0) continue;\n"
"        float3 delta = cone[j].xyz-P;\n"
"        float dist = max(length(delta),0.001);\n"
"        float3 dir = delta/dist;\n"
"        float edge = smoothstep(cone[j+1].w,cone[j+2].x,dot(-dir,cone[j+1].xyz));\n"
"        float weight = edge*saturate((cone[j].w-dist)*cone[j+2].y)*cone[j+2].z;\n"
"        localDir += dir*weight;\n"
"        lampSum += cone[j].xyz*weight; lampWeight+=weight;\n"
"        localWeight += weight;\n"
"        lightDistance = lerp(lightDistance,min(lightDistance,dist),weight);\n"
"      }\n"
"      localWeight = saturate(localWeight);\n"
"      float3 mixL = L*(1.0-localWeight)+localDir;\n"
"      if (dot(mixL,mixL)>0.001) L = normalize(mixL);\n"
"    }\n"
"    float facing = saturate(dot(N, L) * 3.0 + 0.1);   /* a surface turned away from the light is dark already */\n"
"    float jit = (bayer[(hq.x & 3) + (hq.y & 3) * 4] + 0.5) / 16.0;\n"
"    float sh = 0.0;\n"
"    float3 S0 = P + N * (0.015 + 0.002 * w);\n"
"    float Rr = lerp(p5.x, lightDistance, localWeight);\n"
"    if (L.z < -0.01) Rr = min(Rr, max(S0.z - 0.06, 0.0) / (-L.z));   /* the ray must stay in front of the camera */\n"
"    float3 E = S0 + L * Rr;\n"
"    float2 pa = float2(S0.x / (S0.z * p0.z) * 0.5 + 0.5, 0.5 - S0.y / (S0.z * p0.w) * 0.5) * p2.xy;\n"
"    float2 pb = float2(E.x / (E.z * p0.z) * 0.5 + 0.5, 0.5 - E.y / (E.z * p0.w) * 0.5) * p2.xy;\n"
"    float D = length(pb - pa);                         /* the ray's length on the screen, pixels */\n"
"    float capPx = p5.w*(1.0+.65*localWeight);\n"
"    float f = D > capPx ? capPx / D : 1.0;\n"
"    D *= f;\n"
"    int m = (int)clamp(ceil(D / (2.5 * p2.y / 1080.0)), 3.0, p4.w);   /* one sample every ~2.5 px (at 1080p): the shadow of a thin object stays one smooth piece instead of a stack of copies */\n"
"    [loop] for (int k = 0; k < m; k++) {\n"
"      float t = (k + 0.25 + 0.75 * jit) / m;\n"
"      float3 S = S0 + L * (Rr * f * t);\n"
"      float2 suv = float2(S.x / (S.z * p0.z) * 0.5 + 0.5, 0.5 - S.y / (S.z * p0.w) * 0.5);\n"
"      if (suv.x < 0.0 || suv.y < 0.0 || suv.x >= 1.0 || suv.y >= 1.0) break;\n"
"      float ws = wat(int2(suv * p2.xy));\n"
"      float dz = S.z - ws;\n"
"      if (dz > 0.01 + 0.003 * w && dz < p5.z) { sh = 1.0 - 0.7 * t; break; }   /* the first thing in the way decides: dark at the contact, softer farther out */\n"
"    }\n"
"    ao *= 1.0 - p5.y * sh * facing;\n"
"    /* Soft ground projections also work when the player is absent from depth. */\n"
"    [branch] if (localWeight>.01 && dot(N,p8.xyz)>.58) {\n"
"      float3 ground = float3(dot(P,p6.xyz),dot(P,p7.xyz),dot(P,p8.xyz));\n"
"      float3 source=lampSum/max(.001,lampWeight);\n"
"      float3 lamp=float3(dot(source,p6.xyz),dot(source,p7.xyz),dot(source,p8.xyz));\n"
"      float shade=0;\n"
"      [unroll] for(int ci=0;ci<4;ci++) {\n"
"        float4 body=caster[ci];\n"
"        float3 rel=ground-body.xyz;\n"
"        float3 axis=body.xyz-lamp;\n"
"        float2 endPt=axis.xy*body.w/max(max(.48,-axis.z-.5*body.w),.55*length(axis.xy));\n"
"        float t=saturate(dot(rel.xy,endPt)/max(.001,dot(endPt,endPt)));\n"
"        float width=.23+.4*t*(1-t);\n"
"        float mask=1-smoothstep(width*.45,width+.10+t*.12,length(rel.xy-t*endPt));\n"
"        mask *= (1-smoothstep(.15,.40,abs(rel.z)))*(1-.43*t);\n"
"        if(body.w>0) shade=max(shade,mask*saturate(-axis.z*3));\n"
"      }\n"
"      ao *= 1-.68*shade*localWeight;\n"
"    }\n"
"  }\n"
"  ao = lerp(ao, 1.0, saturate((w - p1.z * 0.5) / (p1.z * 0.5)));   /* gone by the fade distance */\n"
"  float spec = 0.0;\n"
"  if (p3.y > 0.0) {   /* sun shine: Blinn-Phong lobe with a Fresnel term, from the depth normal; the blur after this removes the normal noise */\n"
"    float3 L = normalize(p4.xyz);\n"
"    float3 V = -normalize(P);\n"
"    float3 Hh = normalize(L + V);\n"
"    float nh = saturate(dot(N, Hh));\n"
"    float nlt = smoothstep(0.0, 0.2, dot(N, L));\n"
"    float fr = 0.25 + 0.75 * pow(1.0 - saturate(dot(N, V)), 4.0);\n"
"    float sheen = pow(1.0 - saturate(dot(N, V)), 2.0) * saturate(dot(N, L)) * 0.5;   /* wide grazing-angle sheen: the whole ground far away gets a soft glaze, not only the mirror spot */\n"
"    spec = (pow(nh, p3.z) + sheen) * nlt * fr * p3.y;\n"
"    spec *= 1.0 - saturate((w - 0.6 * p3.w) / (0.4 * p3.w));       /* depth precision is poor far away: no shine there */\n"
"    spec *= ao;                                                     /* not inside the creases and contact shadows */\n"
"    spec = min(spec, 1.0);\n"
"  }\n"
"  float upm = p9.x > 0.0 ? smoothstep(0.55, 0.9, dot(N, p8.xyz)) : 0.0;   /* how much this surface faces up (ground, tops): the wet world's mask */\n"
"  return float4(ao, w, spec, upm);\n"
"}\n"
"float4 psblur(float4 sp : SV_Position) : SV_Target {\n"
"  int2 hq = int2(sp.xy);\n"
"  float4 c = at.Load(int3(hq, 0));\n"
"  if (c.y > 5000.0) return c;\n"
"  float sum = 0.0, ssum = 0.0, msum = 0.0, ws = 0.0;\n"
"  [unroll] for (int y = -2; y <= 1; y++)\n"
"  [unroll] for (int x = -2; x <= 1; x++) {\n"
"    int2 qq = clamp(hq + int2(x, y), int2(0, 0), int2(p2.zw) - 1);\n"
"    float4 v = at.Load(int3(qq, 0));\n"
"    float k = saturate(1.0 - abs(v.y - c.y) / (0.08 * c.y + 0.1));\n"
"    sum += v.x * k; ssum += v.z * k; msum += v.w * k; ws += k;\n"
"  }\n"
"  return float4(ws > 0.0 ? sum / ws : c.x, c.y, ws > 0.0 ? ssum / ws : c.z, ws > 0.0 ? msum / ws : c.w);\n"
"}\n"
"float4 pscomp(float4 sp : SV_Position) : SV_Target {\n"
"  int2 q = int2(sp.xy);\n"
"  float w = wat(q);\n"
"  float half1 = 1.0;\n"
"  if (p1.w > 2.5 && w > 5000.0) return float4(0, 0, 0, 1);   /* shine debug: sky black */\n"
"  if (p1.w > 1.5 && p1.w < 2.5) return float4(frac(min(w, 400.0) / 2.0), frac(min(w, 400.0) / 20.0), w > 5000.0 ? 1.0 : 0.0, 1.0);   /* depth bands: red 2 m, green 20 m, blue sky */\n"
"  if (w > 5000.0) return p1.w > 0.5 ? float4(0.4, 0.6, 1.0, 1.0) : float4(half1, half1, half1, 1);   /* debug: sky is blue */\n"
"  float2 hp = sp.xy * 0.5 - 0.5;\n"
"  int2 b = int2(floor(hp));\n"
"  float2 f = hp - floor(hp);\n"
"  float sum = 0.0, ssum = 0.0, msum = 0.0, ws = 0.0;\n"
"  [unroll] for (int dy = 0; dy < 2; dy++)\n"
"  [unroll] for (int dx = 0; dx < 2; dx++) {\n"
"    int2 hq = clamp(b + int2(dx, dy), int2(0, 0), int2(p2.zw) - 1);\n"
"    float4 v = at.Load(int3(hq, 0));\n"
"    float bw = (dx ? f.x : 1.0 - f.x) * (dy ? f.y : 1.0 - f.y);\n"
"    float k = bw * (0.001 + saturate(1.0 - abs(v.y - w) / (0.06 * w + 0.08)));\n"
"    sum += v.x * k; ssum += v.z * k; msum += v.w * k; ws += k;\n"
"  }\n"
"  float ao = sum / ws, spec = ssum / ws;\n"
"  ao *= 1.0 - p9.y * (0.35 + 0.65 * (msum / ws));   /* wet: the ground and the tops darken most, walls a little */\n"
"  if (p1.w > 2.5) return float4(spec, spec, spec, 1.0);   /* shine debug: the shine alone on black */\n"
"  return float4(ao, ao, ao, 1.0);\n"
"}\n"
"Texture2D<float4> sc : register(t2);\n"
"Texture2D<float4> glt : register(t3);   /* the gloss target: (gloss from the material map, view depth it was written at, metallic) */\n"
"float4 psspec(float4 sp : SV_Position) : SV_Target {   /* added over the scene (blend one + one): a white-warm glint, only on surfaces the scene shows lit, scaled by their brightness */\n"
"  int2 q = int2(sp.xy);\n"
"  float w = wat(q);\n"
"  if (w > 5000.0) return float4(0, 0, 0, p1.w > 2.5 ? 1.0 : 0.0);\n"
"  float2 hp = sp.xy * 0.5 - 0.5;\n"
"  int2 b = int2(floor(hp));\n"
"  float2 f = hp - floor(hp);\n"
"  float ssum = 0.0, msum = 0.0, ws = 0.0;\n"
"  [unroll] for (int dy = 0; dy < 2; dy++)\n"
"  [unroll] for (int dx = 0; dx < 2; dx++) {\n"
"    int2 hq = clamp(b + int2(dx, dy), int2(0, 0), int2(p2.zw) - 1);\n"
"    float4 v = at.Load(int3(hq, 0));\n"
"    float bw = (dx ? f.x : 1.0 - f.x) * (dy ? f.y : 1.0 - f.y);\n"
"    float k = bw * (0.001 + saturate(1.0 - abs(v.y - w) / (0.06 * w + 0.08)));\n"
"    ssum += v.z * k; msum += v.w * k; ws += k;\n"
"  }\n"
"  float spec = ssum / ws;                                   /* the smooth base lobe (half resolution, blurred) */\n"
"  float mk = msum / ws;                                     /* how much the surface faces up */\n"
"  float3 c = sc.Load(int3(q, 0)).rgb;\n"
"  float Y = dot(c, float3(0.30, 0.59, 0.11));\n"
"  float3 P = vpos(q, w);\n"
"  float wl = wat(q + int2(-1, 0)), wr = wat(q + int2(1, 0)), wu = wat(q + int2(0, -1)), wd = wat(q + int2(0, 1));\n"
"  float3 gx3 = abs(wr - w) < abs(wl - w) ? vpos(q + int2(1, 0), wr) - P : P - vpos(q + int2(-1, 0), wl);\n"
"  float3 gy3 = abs(wd - w) < abs(wu - w) ? vpos(q + int2(0, 1), wd) - P : P - vpos(q + int2(0, -1), wu);\n"
"  float3 N = cross(gx3, gy3);\n"
"  float nl = length(N);\n"
"  float det = 0.0;\n"
"  if (nl > 1e-8 && p3.y > 0.0) {   /* the texture's own relief: brightness steps tilt the surface, so stones, cracks and grain catch the sun on their own and the rest stays dull */\n"
"    N /= nl;\n"
"    if (dot(N, P) > 0.0) N = -N;\n"
"    float Yl = dot(sc.Load(int3(clamp(q + int2(-2, 0), int2(0, 0), int2(p2.xy) - 1), 0)).rgb, float3(0.30, 0.59, 0.11));\n"
"    float Yr = dot(sc.Load(int3(clamp(q + int2(2, 0), int2(0, 0), int2(p2.xy) - 1), 0)).rgb, float3(0.30, 0.59, 0.11));\n"
"    float Yu = dot(sc.Load(int3(clamp(q + int2(0, -2), int2(0, 0), int2(p2.xy) - 1), 0)).rgb, float3(0.30, 0.59, 0.11));\n"
"    float Yd = dot(sc.Load(int3(clamp(q + int2(0, 2), int2(0, 0), int2(p2.xy) - 1), 0)).rgb, float3(0.30, 0.59, 0.11));\n"
"    float3 Tx = normalize(gx3), Ty = normalize(gy3);\n"
"    float3 Nb = normalize(N - (Tx * (Yr - Yl) + Ty * (Yd - Yu)) * 3.0);\n"
"    float3 L = normalize(p4.xyz);\n"
"    float3 V = -normalize(P);\n"
"    float3 Hh = normalize(L + V);\n"
"    float nh = saturate(dot(Nb, Hh));\n"
"    float nlt = smoothstep(0.0, 0.2, dot(N, L));\n"
"    float fr = 0.3 + 0.7 * pow(1.0 - saturate(dot(N, V)), 4.0);\n"
"    det = pow(nh, p3.z * 2.5) * nlt * fr * p3.y * 3.0;\n"
"    det *= 1.0 - saturate((w - 0.6 * p3.w) / (0.4 * p3.w));\n"
"  }\n"
"  float4 gm = glt.Load(int3(q, 0));\n"
"  float ed = 1.0 - zt.Load(int3(q, 0));                           /* 1 - depth: small numbers keep their precision in the 16-bit target */\n"
"  bool mapped = gm.y > 0.0 && abs(gm.y - ed) < 0.05 * ed + 2e-6;   /* a gloss map wrote this pixel (and nothing nearer was drawn since) */\n"
"  if (p1.w > 3.5) return float4(mapped ? gm.x : 0.0, (gm.y > 0.0 && !mapped) ? 1.0 : 0.0, gm.y > 0.0 ? 0.0 : 0.5, 1.0);   /* gloss debug: red = the map's gloss, green = a map wrote here but something nearer was drawn since (or the depth differs), blue = no map here */\n"
"  float g = mapped ? smoothstep(0.04, 0.30, Y) * gm.x * 2.0        /* 0.5 = the default look, white = twice it, black = none; shadows still do not shine */\n"
"                   : smoothstep(0.10, 0.60, Y);                    /* no map: dark / shadowed surfaces do not shine; bright ones do */\n"
"  float mt = mapped ? gm.z : 0.0;                                  /* metallic: a harder glint that takes the surface's own colour */\n"
"  float s = (spec * 0.25 + det) * g * (1.0 + 1.5 * mt);\n"
"  if (p1.w > 2.5) return float4(s, s, s, 1.0);                /* shine debug */\n"
"  float3 tint = lerp(float3(1.0, 0.96, 0.88), c / max(Y, 0.05), 0.25 + 0.6 * mt);\n"
"  float3 wadd = float3(0.0, 0.0, 0.0);\n"
"  if (p9.x > 0.0) {   /* the wet world: a sky glaze on up-facing surfaces and rain ripples on flat ground */\n"
"    float3 Nf = nl > 1e-8 ? cross(gx3, gy3) / nl : float3(0.0, 0.0, 1.0);\n"
"    if (dot(Nf, P) > 0.0) Nf = -Nf;\n"
"    float3 V2 = -normalize(P);\n"
"    float fr2 = 0.06 + 0.94 * pow(1.0 - saturate(dot(Nf, V2)), 4.0);\n"
"    float gate = smoothstep(0.04, 0.35, Y) * (1.0 - smoothstep(25.0, 60.0, w));   /* dark places and far away: nothing to mirror / no depth precision */\n"
"    wadd += float3(0.80, 0.88, 1.0) * (p9.x * mk * (0.03 + 0.55 * fr2) * p9.z * gate);\n"
"    if (mk > 0.5 && w < 22.0 && dot(Nf, p8.xyz) > 0.9) {\n"
"      float wl3 = wat(q + int2(-3, 0)), wr3 = wat(q + int2(3, 0)), wu3 = wat(q + int2(0, -3)), wd3 = wat(q + int2(0, 3));\n"
"      float3 a3 = vpos(q + int2(3, 0), wr3) - vpos(q + int2(-3, 0), wl3);\n"
"      float3 b3 = vpos(q + int2(0, 3), wd3) - vpos(q + int2(0, -3), wu3);\n"
"      float3 N3 = cross(a3, b3);\n"
"      N3 = dot(N3, N3) > 1e-12 ? normalize(N3) : Nf;\n"
"      if (dot(N3, P) > 0.0) N3 = -N3;\n"
"      if (dot(N3, p8.xyz) > 0.96 && dot(Nf, N3) > 0.95) {      /* flat over a wider patch: the ground, not a shoulder or a helmet */\n"
"        float2 W = float2(dot(p6.xyz, P) + p6.w, dot(p7.xyz, P) + p7.w);   /* the ground position in the world: ripples stay where they are */\n"
"        float cs = 0.55;\n"
"        float2 id = floor(W / cs);\n"
"        float pix = w * 2.0 * p0.w / p2.y;                          /* metres per pixel here */\n"
"        float wd0 = max(0.010, 1.4 * pix);\n"
"        float rg = 0.0;\n"
"        [unroll] for (int j = -1; j <= 1; j++) {\n"
"          [unroll] for (int i = -1; i <= 1; i++) {\n"
"            float2 cell = id + float2(i, j);\n"
"            float3 h = float3(rh(cell), rh(cell + 7.7), rh(cell + 19.3));\n"
"            if (h.x > p9.x * 0.85) continue;                        /* drier: fewer drops land */\n"
"            float T = 0.55 + 0.9 * h.y;\n"
"            float ph = frac(p9.w / T + h.z * 7.3);\n"
"            float2 c0 = (cell + 0.15 + 0.7 * float2(rh(cell + 3.1), rh(cell + 11.9))) * cs;\n"
"            float2 dv = W - c0;\n"
"            float d = length(dv);\n"
"            float u = (d - ph * 0.20) / wd0;\n"
"            float a = (1.0 - ph) * (1.0 - ph);\n"
"            rg += a * exp(-u * u);\n"
"            float sp0 = saturate(1.0 - ph / 0.12);                  /* the splash: a bright dot where the drop lands, gone in a tenth of a second */\n"
"            float dn = d / (wd0 * 1.6);\n"
"            rg += 1.6 * sp0 * exp(-dn * dn);\n"
"          }\n"
"        }\n"
"        float fadeR = 1.0 - smoothstep(10.0, 22.0, w);\n"
"        wadd += float3(0.85, 0.92, 1.0) * (min(rg, 1.5) * 0.45 * min(1.0, 0.012 / wd0 + 0.25) * gate * fadeR);\n"
"      }\n"
"    }\n"
"  }\n"
"  return float4(s * tint + wadd, 0.0);\n"
"}\n"
"cbuffer XLC : register(b2) {\n"
"  float4 xh;        /* x = number of lights */\n"
"  float4 xp[4];     /* view-space position, radius (m) */\n"
"  float4 xc[4];     /* colour times the light's strength right now */\n"
"  float4 xq[4];     /* the light point itself, view space, not lifted (the debug picture) */\n"
"  float4 xu;        /* world up (z) in view space */\n"
"};\n"
"float4 xanc(int i) {   /* the light point re-anchored to the picture: the depth under its cross pixel is the real distance in the depth's own scale; centre and radius follow it, so the disc sits on the point. w = the scale k */\n"
"  float3 L = xq[i].xyz;\n"
"  float k = 1.0;\n"
"  if (xq[i].w > 0.5 && L.z > 0.05) {\n"
"    float2 pl = float2(L.x / (L.z * p0.z) * 0.5 + 0.5, 0.5 - L.y / (L.z * p0.w) * 0.5);\n"
"    if (pl.x > 0.0 && pl.y > 0.0 && pl.x < 1.0 && pl.y < 1.0) {\n"
"      float wc = wat(int2(pl * p2.xy));\n"
"      float kk = wc / L.z;\n"
"      if (wc < 5000.0 && kk > 0.3 && kk < 3.0) {\n"
"        L = float3((pl.x * 2.0 - 1.0) * p0.z * wc, (1.0 - pl.y * 2.0) * p0.w * wc, wc);\n"
"        k = kk;\n"
"      }\n"
"    }\n"
"  }\n"
"  return float4(L, k);\n"
"}\n"
"float4 psxl(float4 sp : SV_Position) : SV_Target {   /* explosion light, added (one + one) over the finished world picture */\n"
"  int2 q = int2(sp.xy);\n"
"  float w = wat(q);\n"
"  float crossv = 0.0;\n"
"  if (xh.y > 0.5) {   /* debug: a white cross where the light point projects on the screen (view position and the field of view only, no depth read) */\n"
"    [loop] for (int m0 = 0; m0 < 4; m0++) {\n"
"      if (float(m0) >= xh.x) break;\n"
"      float3 L0 = xq[m0].xyz;\n"
"      if (L0.z > 0.05) {\n"
"        float2 pl = float2(L0.x / (L0.z * p0.z) * 0.5 + 0.5, 0.5 - L0.y / (L0.z * p0.w) * 0.5) * p2.xy;\n"
"        float2 dd = abs(sp.xy - pl);\n"
"        if ((dd.x < 2.0 && dd.y < 24.0) || (dd.y < 2.0 && dd.x < 24.0)) crossv = 1.0;\n"
"      }\n"
"    }\n"
"  }\n"
"  if (w > 5000.0) return float4(crossv, crossv, crossv, 0.0);\n"
"  float3 P = vpos(q, w);\n"
"  float wl = wat(q + int2(-1, 0)), wr = wat(q + int2(1, 0)), wu = wat(q + int2(0, -1)), wd = wat(q + int2(0, 1));\n"
"  float3 gx3 = abs(wr - w) < abs(wl - w) ? vpos(q + int2(1, 0), wr) - P : P - vpos(q + int2(-1, 0), wl);\n"
"  float3 gy3 = abs(wd - w) < abs(wu - w) ? vpos(q + int2(0, 1), wd) - P : P - vpos(q + int2(0, -1), wu);\n"
"  float3 N = cross(gx3, gy3);\n"
"  float nl = length(N);\n"
"  N = nl > 1e-8 ? N / nl : float3(0.0, 0.0, -1.0);\n"
"  if (dot(N, P) > 0.0) N = -N;\n"
"  float3 c = sc.Load(int3(q, 0)).rgb;\n"
"  float jit = (bayer[(q.x & 3) + (q.y & 3) * 4] + 0.5) / 16.0;\n"
"  float3 add = float3(0.0, 0.0, 0.0);\n"
"  [loop] for (int i = 0; i < 4; i++) {\n"
"    if (float(i) >= xh.x) break;\n"
"    float4 an = xanc(i);\n"
"    float3 Lv = an.xyz + (xp[i].xyz - xq[i].xyz) * an.w - P;\n"
"    float d = length(Lv);\n"
"    float R = xp[i].w * an.w;\n"
"    if (d >= R) continue;\n"
"    float a = 1.0 - d / R;\n"
"    a *= a;\n"
"    float f = 0.30 + 0.70 * saturate(dot(N, Lv / max(d, 1e-3)));   /* wrapped: the depth normal is noisy, a flat cut-off would crawl */\n"
"    float vis = 1.0;\n"
"    [loop] for (int k = 0; k < 6; k++) {   /* a wall between this pixel and the fire: the ray toward the light meets something nearer than itself */\n"
"      float t = (float(k) + 0.5 + jit) / 6.0 * 0.94;\n"
"      float3 S = P + Lv * t;\n"
"      if (S.z < 0.05) continue;\n"
"      float2 suv = float2(S.x / (S.z * p0.z) * 0.5 + 0.5, 0.5 - S.y / (S.z * p0.w) * 0.5);\n"
"      if (suv.x < 0.0 || suv.y < 0.0 || suv.x >= 1.0 || suv.y >= 1.0) continue;\n"
"      float ws = wat(int2(suv * p2.xy));\n"
"      float dz = S.z - ws;\n"
"      if (dz > 0.25 + 0.02 * S.z && dz < 3.0) { vis = 0.2; break; }\n"
"    }\n"
"    add += xc[i].rgb * (a * f * vis);\n"
"  }\n"
"  if (xh.y > 0.5) {   /* debug: purple where the light reaches, a yellow ring every 1.5 m of 3D distance from the un-lifted light point (from the depth), the white cross = where that point projects */\n"
"    float da = 0.0, rg = 0.0;\n"
"    [loop] for (int m = 0; m < 4; m++) {\n"
"      if (float(m) >= xh.x) break;\n"
"      float4 am = xanc(m);\n"
"      float dm = length(am.xyz + (xp[m].xyz - xq[m].xyz) * am.w - P);\n"
"      da = max(da, saturate(1.0 - dm / (xp[m].w * am.w)));\n"
"      float3 dv = am.xyz - P;\n"
"      float dh = length(dv - dot(dv, xu.xyz) * xu.xyz);   /* rings on the ground plane: distance along the floor from the point's footprint */\n"
"      if (dh < 15.0 && frac(dh / 1.5) < 0.10) rg = 1.0;\n"
"    }\n"
"    float3 dc = da * float3(0.5, 0.0, 0.5) + rg * float3(0.6, 0.5, 0.0);\n"
"    return float4(lerp(dc, float3(1.0, 1.0, 1.0), crossv), 0.0);\n"
"  }\n"
"  float3 lit = add * (c * 1.5 + 0.04);              /* the surface's own colour carries the light: a red wall glows red-orange, a grey road orange-grey */\n"
"  return float4(lit, 0.0);\n"
"}\n"
"Texture2D<float4> cl : register(t4);   /* clouds: rgb = how lit, a = density */\n"
"Texture2D<float4> sr : register(t5);   /* stars */\n"
"Texture2D<float4> mn : register(t6);   /* the moon: disc radius 0.4 of the width, a = disc */\n"
"Texture2D<float2> yp : register(t7);   /* the sky's average brightness (x), smoothed over time, and whether it was ever measured (y): the day / night decision must not follow every pixel or every flash */\n"
"SamplerState ss : register(s0);\n"
"bool issky(int2 q) {                      /* nothing nearer than about 2 km drawn here: a little below the AO passes' own test, so a sky dome drawn at the far end of the depth range does not flip between sky and not-sky from frame to frame */\n"
"  q = clamp(q, int2(0, 0), int2(p2.xy) - 1);\n"
"  return zt.Load(int3(q, 0)) >= 0.99995;\n"
"}\n"
"float4 psavg(float4 sp : SV_Position) : SV_Target {   /* one pixel: the average brightness of the sky pixels on a grid over the screen, eased into the last value */\n"
"  float sum = 0.0, n = 0.0;\n"
"  [loop] for (int j = 0; j < 8; j++) {\n"
"    [loop] for (int i = 0; i < 12; i++) {\n"
"      int2 q = int2(float2((i + 0.5) / 12.0, (j + 0.5) / 8.0 * 0.8) * p2.xy);\n"
"      if (issky(q)) { sum += dot(sc.Load(int3(q, 0)).rgb, float3(0.30, 0.59, 0.11)); n += 1.0; }\n"
"    }\n"
"  }\n"
"  float2 pv = yp.Load(int3(0, 0, 0));\n"
"  float avg = n >= 3.0 ? sum / n : pv.x;\n"
"  float y = (pv.y < 0.5 && n >= 3.0) ? avg : lerp(pv.x, avg, n >= 3.0 ? 0.03 : 0.0);\n"
"  return float4(y, (pv.y > 0.5 || n >= 3.0) ? 1.0 : 0.0, 0.0, 0.0);\n"
"}\n"
"float2 dome(float2 uv) {                   /* the flat dome the clouds and stars live on: the same cloud stays over the same place */\n"
"  float3 dv = normalize(float3((uv.x * 2.0 - 1.0) * p0.z, (1.0 - uv.y * 2.0) * p0.w, 1.0));\n"
"  float3 wd = float3(dot(dv, p6.xyz), dot(dv, p7.xyz), dot(dv, p8.xyz));\n"
"  return wd.xy / max(wd.z + 0.18, 0.08);\n"
"}\n"
"float4 pssun(float4 sp : SV_Position) : SV_Target {\n"
"  float2 xy = (sp.xy / p2.xy * 2.0 - 1.0)*float2(p0.z,-p0.w);\n"
"  float3 v = normalize(float3(xy,1));\n"
"  float3 world = float3(dot(v,p6.xyz),dot(v,p7.xyz),dot(v,p8.xyz));\n"
"  float3 delta = world-solar.xyz;\n"
"  float d2=dot(delta,delta);\n"
"  if (solar.w<=0 || d2>.16 || !issky(int2(sp.xy))) return 0;\n"
"  float hot = saturate(solar.w-1);\n"
"  float rad = lerp(.022,.026,hot);\n"
"  float aa = clamp(2.0*p0.z/p2.x,.0003,.008);\n"
"  float disc = 1-smoothstep(rad-aa,rad+aa,sqrt(d2));\n"
"  float halo = .28*exp(-d2/.0028)+.085*exp(-d2/.022);\n"
"  float3 tint = lerp(float3(.67,.84,1),float3(1,.77,.25),hot);\n"
"  float3 core = lerp(float3(.89,.96,1),float3(1,.98,.77),hot);\n"
"  float alpha = disc*lerp(.89,1,hot);\n"
"  float3 rgb = core*alpha + tint*halo*(1-alpha)*lerp(.64,1.25,hot);\n"
"  return float4(rgb,alpha)*(1-.75*saturate(p10.z));\n"
"}\n"
"float4 pssky(float4 sp : SV_Position) : SV_Target {   /* premultiplied, blend one / inverse source alpha: stars, then the moon, then the clouds over them; only where nothing was drawn (the sky) */\n"
"  int2 q = int2(sp.xy);\n"
"  if (!issky(q) || ((int)p9.z & 16)) return float4(0.0, 0.0, 0.0, 0.0);      /* not the sky: no picture is read at all */\n"
"  float2 uv = sp.xy / p2.xy;\n"
"  float3 dv = normalize(float3((uv.x * 2.0 - 1.0) * p0.z, (1.0 - uv.y * 2.0) * p0.w, 1.0));\n"
"  float3 wd = float3(dot(dv, p6.xyz), dot(dv, p7.xyz), dot(dv, p8.xyz));   /* this pixel's direction in the world, z up */\n"
"  float t = p10.x, zu = wd.z;\n"
"  float2 dm = dome(uv);\n"
"  float fp = max(length(dome(uv + float2(1.0 / p2.x, 0.0)) - dm), length(dome(uv + float2(0.0, 1.0 / p2.y)) - dm));   /* the dome distance one pixel covers: the mip level */\n"
"  float4 c1 = cl.SampleLevel(ss, dm * 0.34 + float2(t * 0.0035, t * 0.0012), log2(max(fp * 0.34 * 2048.0, 1.0)));\n"
"  float4 c2 = cl.SampleLevel(ss, dm * 0.71 + float2(0.37 - t * 0.006, 0.21 + t * 0.002), log2(max(fp * 0.71 * 2048.0, 1.0)));\n"
"  float4 st = sr.SampleLevel(ss, dm * 0.55 + 0.5, log2(max(fp * 0.55 * 2048.0, 1.0)));\n"
"  float3 md = p11.xyz;\n"
"  float3 mr = normalize(cross(float3(0.0, 0.0, 1.0), md));\n"
"  float3 mu = cross(md, mr);\n"
"  float dd = dot(wd, md);\n"
"  float2 mp = float2(dot(wd, mr), dot(wd, mu)) / max(dd, 0.05);\n"
"  float2 muv = 0.5 + float2(mp.x, -mp.y) / (5.0 * p11.w);\n"
"  float4 mc = mn.SampleLevel(ss, muv, log2(max(1024.0 * (2.0 * p0.z / p2.x) / (5.0 * p11.w), 1.0)));\n"
"  float inr = (dd > 0.0 && muv.x > 0.0 && muv.y > 0.0 && muv.x < 1.0 && muv.y < 1.0) ? 1.0 : 0.0;\n"
"  float3 c0 = sc.Load(int3(q, 0)).rgb;                                       /* the game's own sky here */\n"
"  float Y = dot(c0, float3(0.30, 0.59, 0.11));\n"
"  float2 ys = yp.Load(int3(0, 0, 0));\n"
"  float Ys = ys.y > 0.5 ? ys.x : Y;                                          /* the smoothed average, not this pixel */\n"
"  float night = p10.y >= 0.0 ? p10.y : 1.0 - smoothstep(0.06, 0.30, Ys);\n"
"  float oc = saturate(p10.z);\n"
"  float hz = smoothstep(0.0, 0.22, zu);                                       /* nothing at the horizon: it fades into the game's haze */\n"
"  float thr = 1.0 - p10.w;\n"
"  float a1 = smoothstep(thr - 0.30, thr + 0.30, c1.a), a2 = smoothstep(thr - 0.30, thr + 0.30, c2.a) * 0.6;\n"
"  float aC = max(a1, a2);\n"
"  aC = lerp(aC, max(aC, 0.80), oc);                                             /* rain: a near-solid grey lid whose cloud shapes still show */\n"
"  aC *= hz;\n"
"  float lit = lerp(max(c1.r, c2.r * 0.8), 0.30 + 0.55 * max(c1.r, c2.r * 0.8), oc);   /* rain keeps the cloud's light and dark */\n"
"  float L = clamp(Ys * 1.5 + 0.07, 0.07, 1.0);\n"
"  int om = (int)p9.z;                                                          /* flicker hunt: RECOMP_SKY_OFF bits 1 stars, 2 moon, 4 clouds, 8 per-pixel tint */\n"
"  float3 tint = (om & 8) ? float3(1.0, 1.0, 1.0) : clamp(lerp(float3(1.0, 1.0, 1.0), c0 / max(Y, 0.04), 0.25), 0.0, 2.0);\n"
"  float3 crgb = lit * L * tint * (1.0 - 0.35 * oc);\n"
"  crgb += float3(0.016, 0.021, 0.034) * (0.5 + lit) * night;                  /* night clouds are dark blue-grey, not black */\n"
"  crgb *= lerp(1.0, 0.6, night);\n"
"  crgb += float3(0.030, 0.036, 0.048) * oc * (0.4 + lit);                      /* a rainy night sky is not black: the cloud lid is lit a little from below */\n"
"  float vm = night * (1.0 - oc);                                             /* the moon and the stars: night, and no rain */\n"
"  crgb += float3(0.62, 0.70, 0.95) * lit * pow(saturate(dd), 24.0) * vm * 0.55;   /* clouds near the moon catch its light */\n"
"  float ma = mc.a * inr * vm;\n"
"  float R2 = p11.w * p11.w;\n"
"  float3 glow = float3(0.70, 0.78, 1.0) * (0.10 * exp(-2.0 * (1.0 - dd) / (R2 * 9.0)) + 0.016 * exp(-2.0 * (1.0 - dd) / (R2 * 120.0))) * vm * (dd > 0.0 ? 1.0 : 0.0);\n"
"  float sl = smoothstep(0.20, 0.75, dot(st.rgb, float3(0.30, 0.59, 0.11)));          /* only the star dots: the photo's blue haze and milky way glow are cut off */\n"
"  float3 stars = float3(0.92, 0.95, 1.0) * sl * 0.8 * vm * smoothstep(0.02, 0.25, zu);\n"
"  if (om & 1) stars = float3(0.0, 0.0, 0.0);\n"
"  if (om & 2) { ma = 0.0; glow = float3(0.0, 0.0, 0.0); }\n"
"  if (om & 4) aC = 0.0;\n"
"  float3 acc = stars;\n"
"  acc = acc * (1.0 - ma) + mc.rgb * 0.85 * ma + glow;\n"
"  float accA = ma;\n"
"  acc = acc * (1.0 - aC) + crgb * aC;\n"
"  accA = aC + accA * (1.0 - aC);\n"
"  return float4(acc, accA);\n"
"}\n"
"float4 psmb(float4 sp : SV_Position) : SV_Target {   /* camera TURN blur: where was the direction through this pixel on last frame's screen? walking does not count */\n"
"  int2 q = int2(sp.xy);\n"
"  float4 c0 = sc.Load(int3(q, 0));\n"
"  if (p15.x <= 0.0) return c0;\n"
"  float3 v = vpos(q, 1.0);\n"
"  float3 d = float3(dot(v, p6.xyz), dot(v, p7.xyz), dot(v, p8.xyz));       /* a world direction: no depth and no position, so trees, sky and walls are all alike */\n"
"  float3 vp = p12.xyz * d.x + p13.xyz * d.y + p14.xyz * d.z;               /* the same direction in last frame's view space */\n"
"  if (vp.z < 0.05) return c0;\n"
"  float2 uv = (float2(q) + 0.5) / p2.xy;\n"
"  float2 uvp = float2(vp.x / (vp.z * p0.z) * 0.5 + 0.5, 0.5 - vp.y / (vp.z * p0.w) * 0.5);\n"
"  float2 vel = (uv - uvp) * p2.xy * p15.x;                                 /* pixels the picture turned, times shutter / frame time */\n"
"  float len = length(vel);\n"
"  float keep = smoothstep(0.16, 0.55, length((uv - 0.5) * float2(p2.x / p2.y, 1.0)));   /* the aim in the middle stays sharp */\n"
"  float amt = min(max(len - p15.w, 0.0) * keep, p15.y);                     /* p15.w: a slow turn stays sharp */\n"
"  if (amt < 0.75) return c0;\n"
"  vel *= amt / len;\n"
"  float n = p15.z, j = rh(sp.xy);\n"
"  float3 sum = float3(0.0, 0.0, 0.0);\n"
"  [loop] for (int i = 0; i < 24; i++) {\n"
"    if (float(i) >= n) break;\n"
"    float t = (float(i) + j) / n - 0.5;\n"
"    int2 s = clamp(int2(float2(q) + 0.5 + vel * t), int2(0, 0), int2(p2.xy) - 1);\n"
"    sum += sc.Load(int3(s, 0)).rgb;\n"
"  }\n"
"  return float4(sum / n, c0.a);\n"
"}\n";

static ID3DBlob *ao_compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = fxc_compile(k_ao_hlsl, sizeof k_ao_hlsl - 1, "nv2a_ao", NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[AO] %s: compile failed (0x%08lX)\n%s\n", entry, (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static int ao_init(void)
{
    static const char *const ent[9] = { "psraw", "psblur", "pscomp", "psspec", "pssky", "psavg", "psmb", "psxl", "pssun" };
    ID3DBlob *b;
    D3D11_BUFFER_DESC bd;
    D3D11_BLEND_DESC bl;
    int i;
    if (s_ao_state)
        return s_ao_state > 0;
    s_ao_state = -1;
    if (!(b = ao_compile("vs", "vs_4_0")))
        return 0;
    i = SUCCEEDED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_ao_vs));
    ID3D10Blob_Release(b);
    if (!i)
        return 0;
    for (i = 0; i < 9; i++) {
        HRESULT hr;
        if (!(b = ao_compile(ent[i], "ps_4_0")))
            return 0;
        hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_ao_ps[i]);
        ID3D10Blob_Release(b);
        if (FAILED(hr))
            return 0;
    }
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof(AoCB);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_ao_cb)))
        return 0;
    memset(&bl, 0, sizeof bl);
    bl.RenderTarget[0].BlendEnable = TRUE;                         /* dst * src: the scene darkened by the AO term */
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = 7;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_ao_bs_mul)))
        return 0;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;                 /* the shine pass: dst + src */
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_ao_bs_mul2)))
        return 0;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;      /* the sky pass: src (already multiplied by its alpha) + dst * (1 - alpha) */
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_ao_bs_over)))
        return 0;
    bl.RenderTarget[0].BlendEnable = FALSE;
    bl.RenderTarget[0].RenderTargetWriteMask = 15;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_ao_bs_off)))
        return 0;
    {
        D3D11_DEPTH_STENCIL_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.DepthEnable = FALSE;
        dd.StencilEnable = TRUE;
        dd.StencilReadMask = AO_NOSHADE_BIT;
        dd.StencilWriteMask = 0;
        dd.FrontFace.StencilFailOp = dd.FrontFace.StencilDepthFailOp = dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
        dd.FrontFace.StencilFunc = D3D11_COMPARISON_NOT_EQUAL;   /* (ref & mask) != (stencil & mask): passes where the mark is NOT set */
        dd.BackFace = dd.FrontFace;
        if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &dd, &s_ao_dss_skip)))
            s_ao_dss_skip = NULL;
    }
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof(XlCB);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_xl_cb)))
        return 0;
    s_ao_state = 1;
    return 1;
}

/* The sky pass's three pictures (mods\recomp\sky: clouds.png, stars.png, moon.png) with a full mip chain, and a mirrored linear sampler. A missing
 * file becomes a 1x1 clear texture: that layer is simply not drawn. */
static ID3D11ShaderResourceView *sky_pic(const char *name)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *tx = NULL;
    ID3D11ShaderResourceView *sv = NULL;
    uint32_t w = 0, h = 0, *px = sky_load(name, &w, &h);
    static const uint32_t clear1 = 0;
    memset(&td, 0, sizeof td);
    td.Width = px ? w : 1;
    td.Height = px ? h : 1;
    td.MipLevels = px ? 0 : 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (px ? D3D11_BIND_RENDER_TARGET : 0);
    td.MiscFlags = px ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &tx))) {
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)tx, 0, NULL, px ? (const void *)px : (const void *)&clear1, (px ? w : 1) * 4u, 0);
        if (SUCCEEDED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tx, NULL, &sv)) && px)
            ID3D11DeviceContext_GenerateMips(s_ctx, sv);
        ID3D11Texture2D_Release(tx);
    }
    free(px);
    return sv;
}
static int sky_init(void)
{
    D3D11_SAMPLER_DESC sd;
    if (s_sky_state)
        return s_sky_state > 0;
    s_sky_state = -1;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &s_sky_smp)))
        return 0;
    s_sky_srv[0] = sky_pic("clouds.png");
    s_sky_srv[1] = sky_pic("stars.png");
    s_sky_srv[2] = sky_pic("moon.png");
    if (!s_sky_srv[0] || !s_sky_srv[1] || !s_sky_srv[2])
        return 0;
    {   /* the two 1x1 brightness targets (cleared: "never measured") */
        int i;
        static const float zero[4] = { 0, 0, 0, 0 };
        for (i = 0; i < 2; i++) {
            D3D11_TEXTURE2D_DESC td;
            memset(&td, 0, sizeof td);
            td.Width = td.Height = 1;
            td.MipLevels = td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R16G16_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_sky_yt[i]))
                || FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_sky_yt[i], NULL, &s_sky_yr[i]))
                || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_sky_yt[i], NULL, &s_sky_ys[i])))
                return 0;
            ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_sky_yr[i], zero);
        }
    }
    s_sky_state = 1;
    return 1;
}

/* ---- SKY PLANES (mygame planes.c builds the quads, this draws them) ------------------------------------------------------------------------
 * Two lists of textured quads in screen space (NDC, premultiplied pictures): the planes and tracers on the plane atlas (mods\recomp\planes\atlas.bin,
 * 2048x2048), the explosions on the flip-book atlas (fx.bin, 3072x2048). Drawn right after the sky pictures (same early slot of the frame, before
 * the first smoke or fire draw), only on the pixels the depth buffer says are sky, so buildings, smoke and fire cover them. Day / night: the sky's
 * smoothed brightness (the 1x1 target of stage 5a) darkens the planes at night. Nothing is built or drawn when there is nothing on screen. */
typedef struct { float x, y, z, u, v, r, g, b, a, e, bl; } PlVert;   /* ndc, view depth (a ground shadow), uv, tint (rgb gain, opacity), emissive (no night darkening), belly (pale underside) */
extern int game_planes_build(const float R[3][3], const float eye[3], float tan_h, float tan_v, float W, float H, PlVert *spr, int *nspr, PlVert *fx, int *nfx);
extern float g_pl_dp_a, g_pl_dp_b;
extern unsigned char *planes_bin_load(const char *name, size_t bytes);
#define PLG_MAXV 8190
static PlVert s_plg_spr[PLG_MAXV], s_plg_fx[PLG_MAXV];
static ID3D11VertexShader *s_plg_vs;
static ID3D11PixelShader *s_plg_ps;
static ID3D11InputLayout *s_plg_il;
static ID3D11Buffer *s_plg_vb[2];
static ID3D11RasterizerState *s_plg_rs;
static ID3D11SamplerState *s_plg_smp;
static ID3D11ShaderResourceView *s_plg_tex[2];
static int s_plg_state;                          /* 0 not made, 1 ready, -1 failed */
static const char k_plg_hlsl[] =
"struct VI { float2 p : POSITION; float2 uv : TEXCOORD0; float4 t : COLOR0; float2 eb : TEXCOORD1; float zd : TEXCOORD2; };\n"
"struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 t : COLOR0; float2 eb : TEXCOORD1; float zd : TEXCOORD2; };\n"
"Texture2D<float4> at : register(t0);\n"
"Texture2D<float> zt : register(t1);\n"
"Texture2D<float2> yp : register(t2);\n"
"SamplerState ss : register(s0);\n"
"VO vs(VI i) { VO o; o.p = float4(i.p, 0.0, 1.0); o.uv = i.uv; o.t = i.t; o.eb = i.eb; o.zd = i.zd; return o; }\n"
"float4 ps(VO i) : SV_Target {\n"
"  int2 q = int2(i.p.xy);\n"
"  float zd = zt.Load(int3(q, 0));\n"
"  if (i.eb.y > 3.5) {                                                /* a plane's shadow on the ground */\n"
"    if (zd >= 0.99995) discard;                                    /* only on the world, never on the sky */\n"
"    if (i.zd > zd + 0.0000015) discard;                            /* a nearer surface hides it */\n"
"    float r = length(i.uv);\n"
"    float g = saturate(1.0 - r);\n"
"    return float4(0.0, 0.0, 0.0, g * g * i.t.a);\n"
"  }\n"
"  float bel = i.eb.y;\n"
"  if (i.eb.y > 1.0 && i.eb.y < 2.0) {                             /* the air strike's low plane: hidden only by what is nearer */\n"
"    if (i.zd > zd + 0.0000015) discard;\n"
"    bel = saturate((i.eb.y - 1.25) * 2.0);\n"
"  } else if (zd < 0.99995) discard;                              /* only where nothing was drawn: the sky */\n"
"  float2 ys = yp.Load(int3(0, 0, 0));\n"
"  float night = ys.y > 0.5 ? 1.0 - smoothstep(0.06, 0.30, ys.x) : 0.0;\n"
"  if (i.eb.y > 2.0) {                                                /* an explosion's glow on the sky: a wide soft orange ellipse with a hot centre, nearly additive */\n"
"    float r = length(i.uv);\n"
"    float g = saturate(1.0 - r);\n"
"    float gl = g * g * 0.55 + g * g * g * g * 0.9;\n"
"    float day = lerp(0.40, 1.0, night);\n"
"    float3 col = lerp(i.t.rgb, float3(1.0, 0.88, 0.62), g * g * g);\n"
"    return float4(col * (gl * i.t.a * day), gl * i.t.a * day * 0.10);\n"
"  }\n"
"  float4 c = at.Sample(ss, i.uv);\n"
"  float dk = lerp(1.0, 0.30, night * (1.0 - i.eb.x));\n"
"  float3 rgb = c.rgb;\n"
"  float lum = dot(rgb, float3(0.30, 0.59, 0.11));\n"
"  rgb = lerp(rgb, float3(lum * 0.78, lum * 0.86, lum * 0.98) + 0.05 * c.a, bel * 0.65);   /* seen from below: the pale underside against the sky */\n"
"  rgb *= i.t.rgb * (i.t.a * dk);\n"
"  return float4(rgb, c.a * i.t.a);\n"
"}\n";

static ID3D11ShaderResourceView *planes_tex(const char *name, UINT w, UINT h, int maxmips)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *tx = NULL;
    ID3D11ShaderResourceView *sv = NULL;
    unsigned char *px = planes_bin_load(name, (size_t)w * h * 4u);
    if (!px)
        return NULL;
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 0; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &tx))) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd;
        memset(&sd, 0, sizeof sd);
        sd.Format = td.Format;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MostDetailedMip = 0;
        sd.Texture2D.MipLevels = (UINT)maxmips;               /* the mips a cell / a picture can use before neighbours bleed in */
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)tx, 0, NULL, px, w * 4u, 0);
        if (SUCCEEDED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tx, &sd, &sv)))
            ID3D11DeviceContext_GenerateMips(s_ctx, sv);
        ID3D11Texture2D_Release(tx);
    }
    free(px);
    return sv;
}

static ID3DBlob *planes_compile(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = fxc_compile(k_plg_hlsl, sizeof k_plg_hlsl - 1, "nv2a_planes", NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[PLANES] %s: compile failed (0x%08lX)\n%s\n", entry, (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

static int planes_init(void)
{
    static const D3D11_INPUT_ELEMENT_DESC el[5] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT,          0, 8,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,       0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3DBlob *b;
    D3D11_BUFFER_DESC bd;
    D3D11_RASTERIZER_DESC rd;
    D3D11_SAMPLER_DESC sd;
    int i, ok;
    if (s_plg_state)
        return s_plg_state > 0;
    s_plg_state = -1;
    if (!(b = planes_compile("vs", "vs_4_0")))
        return 0;
    ok = SUCCEEDED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_plg_vs))
      && SUCCEEDED(ID3D11Device_CreateInputLayout(s_dev, el, 5, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &s_plg_il));
    ID3D10Blob_Release(b);
    if (!ok || !(b = planes_compile("ps", "ps_4_0")))
        return 0;
    ok = SUCCEEDED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_plg_ps));
    ID3D10Blob_Release(b);
    if (!ok)
        return 0;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = (UINT)sizeof(PlVert) * PLG_MAXV;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    for (i = 0; i < 2; i++)
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_plg_vb[i])))
            return 0;
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;                                /* a card seen from behind is the same picture, mirrored */
    rd.DepthClipEnable = TRUE;
    if (FAILED(ID3D11Device_CreateRasterizerState(s_dev, &rd, &s_plg_rs)))
        return 0;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &s_plg_smp)))
        return 0;
    s_plg_tex[0] = planes_tex("atlas.bin", 2048, 2048, 5);      /* 512 px pictures: padded 12 px, five levels */
    s_plg_tex[1] = planes_tex("fx.bin", 3072, 2048, 2);         /* 128 px cells: two levels */
    if (!s_plg_tex[0] || !s_plg_tex[1])
        return 0;
    s_plg_state = 1;
    return 1;
}

/* Two parts: part 0 (before the sky's clouds) builds the lists, uploads them and draws the first g_planes_nback vertices of the plane list, the far
 * formations, so the clouds are painted OVER them (they pass behind the clouds); part 1 (after the clouds) draws the rest: near planes, glows, tracers,
 * explosions. */
/* THE WORLD'S STORED DEPTH for everything we draw INTO the world and test against it (chunks, puffs, smoke, snow, pickup icons, pools, flow,
 * wall blood, plane shadows): d = A + B / w, w = view distance in metres. Found 2026-12-17 (the chunks' fix, his test confirmed it): the game's
 * projection (sub_0018B6C0 -> sub_00265F30) is OpenGL-style, the depth buffer holds (z + 1) / 2, near = camera params +0xB0 = 0.05. So
 * A = (1 + s_ao_A) / 2 (= f / (f - n), far 200 km: ~1.0000002) and B = -near * A (-0.05). s_ao_A / s_ao_B read as a D3D matrix give B = -0.1:
 * everything decoded with them sat at TWICE its distance. Steadier than a slope measured from a game draw (compressed positions: +-1e-4 noise).
 * The screen passes (AO, contact shadows, shine, explosion light, motion blur, weapon reflections) still use s_ao_A / s_ao_B: not changed yet. */
extern int blood_puff_cam_near_get(float *near_, float *far_);
static float s_wd_A = 1.0f, s_wd_B = -0.05f;
static uint32_t s_wd_frame = 0xFFFFFFFFu;
static int s_wd_near;                            /* 1: B from the live near; 0: half the old B */
static void wd_ab(float *A, float *B)
{
    if (s_wd_frame != s_frame) {
        float n = 0.0f, f = 0.0f;
        s_wd_frame = s_frame;
        s_wd_A = 0.5f * (1.0f + s_ao_A);
        s_wd_near = blood_puff_cam_near_get(&n, &f);
        s_wd_B = s_wd_near ? -n * s_wd_A : 0.5f * s_ao_B;
        {   static DWORD last;
            if (GetTickCount() - last > 5000u) {
                last = GetTickCount();
                fprintf(stderr, "[WDEPTH] world depth for our things: d = %.7f %+.6f / w (%s; near %.4f far %.1f); old %.7f %+.6f = twice the distance\n",
                        (double)s_wd_A, (double)s_wd_B, s_wd_near ? "game near" : "NO NEAR: half the old B", (double)n, (double)f, (double)s_ao_A, (double)s_ao_B);
            }
        }
    }
    *A = s_wd_A;
    *B = s_wd_B;
}

extern volatile int g_planes_nback;
static int s_plg_n[2], s_plg_nb, s_plg_ready;
static void planes_draw(GpuSurf *s, GpuDepth *z, UINT W, UINT H, ID3D11ShaderResourceView *ysrv, int part)
{
    int *n = s_plg_n, k, any = 0, from, to;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *srv[3];
    UINT stride = (UINT)sizeof(PlVert), off = 0;
    if (part == 0) {
        s_plg_ready = 0;
        n[0] = n[1] = 0; s_plg_nb = 0;
        if (!planes_init())
            return;
        if (s_ao_A > 0.99f) wd_ab(&g_pl_dp_a, &g_pl_dp_b);   /* the world's stored depth (wd_ab): the shadows compare their depth with the scene's */
        if (!game_planes_build(s_cs_R, s_cs_eye, s_plx_tan_h, s_plx_tan_v, (float)W, (float)H, s_plg_spr, &n[0], s_plg_fx, &n[1]))
            return;
        if (n[0] > PLG_MAXV) n[0] = PLG_MAXV;
        if (n[1] > PLG_MAXV) n[1] = PLG_MAXV;
        s_plg_nb = g_planes_nback;
        if (s_plg_nb < 0) s_plg_nb = 0;
        if (s_plg_nb > n[0]) s_plg_nb = n[0];
        s_plg_nb -= s_plg_nb % 3;
        for (k = 0; k < 2; k++) {
            D3D11_MAPPED_SUBRESOURCE mp;
            const PlVert *src = k ? s_plg_fx : s_plg_spr;
            if (n[k] < 3 || FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_plg_vb[k], 0, D3D11_MAP_WRITE_DISCARD, 0, &mp)))
                continue;
            memcpy(mp.pData, src, (size_t)n[k] * sizeof(PlVert));
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_plg_vb[k], 0);
        }
        s_plg_ready = 1;
        if (s_plg_nb < 3)
            return;
    } else if (!s_plg_ready) {
        return;
    }
    vp.TopLeftX = 0; vp.TopLeftY = 0; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    vp.Width = (float)W; vp.Height = (float)H;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_over, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, s_plg_rs);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, s_plg_il);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_plg_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_plg_ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_plg_smp);
    for (k = 0; k < 2; k++) {
        if (part == 0) { if (k) continue; from = 0; to = s_plg_nb; }          /* before the clouds: the far planes only */
        else { from = (k == 0) ? s_plg_nb : 0; to = n[k]; }                   /* after: everything else */
        if (to - from < 3)
            continue;
        srv[0] = s_plg_tex[k]; srv[1] = z->srv; srv[2] = ysrv;
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 3, srv);
        ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &s_plg_vb[k], &stride, &off);
        ID3D11DeviceContext_Draw(s_ctx, (UINT)(to - from), (UINT)from);
        any = 1;
    }
    srv[0] = srv[1] = srv[2] = NULL;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 3, srv);
    (void)any;
}

/* The two half resolution targets (ao, view depth), made again when the scene target's size changes. */
static int ao_targets(UINT w2, UINT h2)
{
    int i;
    if (s_ao_tex[0] && s_ao_w2 == w2 && s_ao_h2 == h2)
        return 1;
    for (i = 0; i < 2; i++) {
        if (s_ao_srv[i]) ID3D11ShaderResourceView_Release(s_ao_srv[i]);
        if (s_ao_rtv[i]) ID3D11RenderTargetView_Release(s_ao_rtv[i]);
        if (s_ao_tex[i]) ID3D11Texture2D_Release(s_ao_tex[i]);
        s_ao_srv[i] = NULL; s_ao_rtv[i] = NULL; s_ao_tex[i] = NULL;
    }
    for (i = 0; i < 2; i++) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = w2;
        td.Height = h2;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;                  /* ao, view depth, shine */
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_ao_tex[i]))
            || FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_ao_tex[i], NULL, &s_ao_rtv[i]))
            || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_ao_tex[i], NULL, &s_ao_srv[i]))) {
            s_ao_w2 = s_ao_h2 = 0;
            return 0;
        }
    }
    s_ao_w2 = w2;
    s_ao_h2 = h2;
    return 1;
}

/* The camera's projection matrix (16 floats, as the game keeps it at params + 0x110): d = A + B / w. D3D's row vector layout has
 * 1 at [2][3] (m[11]), A at [2][2], B at [3][2]; the transposed one has them the other way round. RECOMP_AO_NEAR / _FAR (metres)
 * override it when the matrix is not what we think (the log line tells). */
void nv2a_gpu_ao_proj(const float *m)
{
    static int env = -1, logged, acc_logged;
    static float en, ef;
    float A = 0.0f, B = 0.0f;
    if (env < 0) {
        const char *n = getenv("RECOMP_AO_NEAR"), *f = getenv("RECOMP_AO_FAR");
        en = n ? (float)atof(n) : 0.0f;
        ef = f ? (float)atof(f) : 2000.0f;
        env = (en > 0.0f && ef > en) ? 1 : 0;
    }
    if (env) {
        A = ef / (ef - en);
        B = -ef * en / (ef - en);
    } else if (m[11] > 1e-3f) {
        A = m[10] / m[11]; B = m[14] / m[11];      /* row vectors, w' = m[11] * z (the game's matrix is 20x the usual one: m[11] = 20, m[10] = 20, m[14] = -2 -> d = 1 - 0.1 / z, infinite far plane) */
    } else if (m[14] > 1e-3f) {
        A = m[10] / m[14]; B = m[11] / m[14];      /* the transpose */
    }
    if (A > 0.99f && A < 1.5f && B < -1e-5f && B > -1000.0f) {
        s_ao_A = A;
        s_ao_B = B;
        s_ao_pframe = s_frame;
        gdg_frame();
        if (s_gdg.nproj < 3 && (!s_gdg.nproj || s_gdg.pa[s_gdg.nproj - 1] != A || s_gdg.pb[s_gdg.nproj - 1] != B)) {
            s_gdg.pa[s_gdg.nproj] = A; s_gdg.pb[s_gdg.nproj] = B;
            s_gdg.nproj++;
        }
    }
    if (g_gpu_ao > 0 && (logged < 3 || (!acc_logged && s_ao_pframe == s_frame))) {
        if (s_ao_pframe == s_frame) acc_logged = 1;
        logged++;
        fprintf(stderr, "[AO] projection read: matrix %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f -> A %.6f B %.6f (near %.3f far %.1f) %s\n",
                (double)m[0], (double)m[1], (double)m[2], (double)m[3], (double)m[4], (double)m[5], (double)m[6], (double)m[7],
                (double)m[8], (double)m[9], (double)m[10], (double)m[11], (double)m[12], (double)m[13], (double)m[14], (double)m[15],
                (double)A, (double)B, A > 0.0f ? (double)(-B / A) : 0.0, A > 1.00001f ? (double)(-B / (A - 1.0f)) : 0.0 /* 0 = no far plane */,
                s_ao_pframe == s_frame ? "ACCEPTED" : "REJECTED (set RECOMP_AO_NEAR / RECOMP_AO_FAR)");
    }
}
void nv2a_gpu_ao_config(int level) { g_gpu_ao = level < 0 ? 0 : level > 3 ? 3 : level; }
int  nv2a_gpu_ao_level(void) { int a = g_gpu_ao > g_gpu_cs ? g_gpu_ao : g_gpu_cs; a = nv2a_gpu_xl_active() && g_gpu_xl > a ? g_gpu_xl : a; a = a > g_gpu_spec ? a : g_gpu_spec; a = a > g_gpu_sky ? a : g_gpu_sky; a = a > g_gpu_mb ? a : g_gpu_mb; if ((g_gpu_filter > 0 || PL_ON || lens_water_active()) && a < 1) a = 1; return a > 0 ? a : (nv2a_gpu_wet_on() || game_blood_fx_get()); }   /* the callers only ask "is the world-end marker needed": contact shadows, shine and the wet world ride the same passes */

/* Run the three passes (why: 0 the weapon pass marker, 1 a HUD draw). Never twice in a frame. */
static void wpn_env_capture(ID3D11ShaderResourceView *src, const float *uv, int world);
static void wpn_before_draw(GpuSurf *s);
static float pickup_pulse(void)
{
    float pulse = 0.5f + 0.5f * sinf((GetTickCount() % 2000u) * 0.00314159265f);
    return 0.045f + 0.34f * pulse * pulse;
}
static void crate_world_draw(GpuSurf *s, GpuDepth *z, int inl);    /* crate_world.inl: the weapon crate, at the same border */
static void gib_inline(GpuSurf *s, GpuDepth *z);    /* nv2a_gib.inc: the chunks drawn in the stream, at the border between the solid draws and the first blended one */
static void gib_strip(GpuDepth *zz);                /* nv2a_gib.inc: the world's depth back under them, before anything reads it */
static void gib_snap(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, GpuSurf *s);   /* nv2a_gib.inc: the game's own world transform of this frame, for the chunks */
extern volatile int snow_level,snow_map;
static int ground_snow_on(void){return snow_map && snow_level>0;}
static void ao_run(int why)
{
    static const struct { float radius, strength; int n; } lvl[4] = { { 0, 0, 0 }, { 0.5f, 0.85f, 8 }, { 0.8f, 1.1f, 12 }, { 1.1f, 1.4f, 16 } };
    static float e_rad = -1.0f, e_str = -1.0f, fade = 30.0f;
    static int dbg = -1, sdep;
    GpuSurf *s = s_ao_s;
    GpuDepth *z = s_ao_z;
    int skd = g_gpu_sky;                                      /* the sky's own pictures: the pass also runs for the planes (brightness, depth test) while the sky is Off */
    int lv = g_gpu_ao, cs = g_gpu_cs, sp = g_gpu_spec, sk = skd > 0 ? skd : (PL_ON ? 1 : 0), mb = g_gpu_mb;
    int xl = nv2a_gpu_xl_active() ? g_gpu_xl : 0;             /* explosion light: only while a light is alive */
    static float mb_R[3][3], mb_eye[3];                       /* motion blur: the camera of the last frame that ran the pass */
    static LARGE_INTEGER mb_t;
    static uint32_t mb_frame;
    static int mb_have;
    float wetk = nv2a_gpu_wet_on() ? chr_wet() : 0.0f;       /* the wet world (rain on, the weapon is wet): its pieces ride these passes */
    int ao_any;                                               /* any of the AO-style passes (raw, blur, composite) needed; the sky alone skips them */
    float wetsky = 0.0f;                                      /* the rain the sky sees (wetk is zeroed for the early sky-only run) */
    ID3D11ShaderResourceView *scv_keep = NULL;               /* the scene copy the shine pass made, reused by the sky pass */
    static const struct { float strength, power; } spl[4] = { { 0, 0 }, { 0.40f, 4.0f }, { 0.70f, 7.0f }, { 1.00f, 12.0f } };   /* broad lobes: a flat floor mirrors the sun in ONE spot, a tight lobe made a single small disc */
    static float e_sps = -1.0f, e_spp = 0.0f;
    static int sdbg = -1, gdbg;
    static const struct { float reach, strength, thick; int steps; } csl[4] = { { 0, 0, 0, 0 }, { 0.45f, 0.45f, 0.5f, 8 }, { 0.8f, 0.6f, 0.7f, 12 }, { 1.3f, 0.75f, 1.0f, 16 } };
    AoCB cb;
    D3D11_VIEWPORT vp;
    int nomark;                                               /* no marked draws this frame (or no read-only view): the composite runs on every pixel */
    ID3D11ShaderResourceView *srv2[2], *nosrv[2] = { NULL, NULL };
    UINT W, H, w2, h2;
    if (why == 3 ? s_sky_done == s_frame : s_ao_done == s_frame)
        return;
    if (why != 3)
        gib_strip(NULL);                                          /* chunks drawn in the stream: the passes below must see the world's depth only */
    if (wetk > 1.2f) wetk = 1.2f;
    wetsky = wetk;
    if (why == 3) {   /* the early sky-only run (see draw_common): none of the other passes, they keep their own trigger later in the frame */
        if (sk <= 0) return;
        lv = cs = sp = mb = xl = 0;
        wetk = 0.0f;
    }
    if ((lv <= 0 && cs <= 0 && sp <= 0 && sk <= 0 && mb <= 0 && xl <= 0 && wetk <= 0.0f) || s_on <= 0) { s_ao_skip[0]++; mb_have = 0; return; }
    ao_any = lv > 0 || cs > 0 || sp > 0 || wetk > 0.0f;
    if (!s_ao_pframe || s_frame - s_ao_pframe > 600u) { s_ao_skip[1]++; return; }
    if (nv2a_gpu_world_view_age() > 30u) { s_ao_skip[2]++; return; }
    if (s_ao_draws < 20u) { s_ao_skip[3]++; return; }                 /* a menu, a loading screen, a cutscene card */
    if (!s || !z || !s->used || !z->used || s->tex != s_ao_key_tex || !z->srv) { s_ao_skip[4]++; return; }
    if (!ao_init()) { s_ao_skip[5]++; return; }
    if (e_rad < 0.0f) {
        const char *r = getenv("RECOMP_AO_RADIUS"), *t = getenv("RECOMP_AO_STRENGTH"), *f = getenv("RECOMP_AO_FADE"), *d = getenv("RECOMP_AO_DEBUG");
        e_rad = r ? (float)atof(r) : 0.0f;
        e_str = t ? (float)atof(t) : 0.0f;
        fade = f ? (float)atof(f) : 30.0f;
        if (!(fade > 4.0f && fade < 500.0f)) fade = 30.0f;
        dbg = d ? atoi(d) : 0;
        {   const char *sd = getenv("RECOMP_SKY_DEPTH"); sdep = sd ? atoi(sd) : 0; }   /* the depth grid readback, every 120 frames, without the AO debug picture */
    }
    W = SC_W(s->d.width);
    H = SC_H(s->d.height);
    w2 = (W + 1) / 2;
    h2 = (H + 1) / 2;
    if (!ao_targets(w2, h2))
        return;
    nomark = !(s_ao_marked && z->dsv_ro && s_ao_dss_skip);
    if ((dbg > 0 && s_ao_ran % 180u == 0) || (sdep > 0 && s_frame % 120u == 0)) {   /* debug only: read the depth plane back (a stall) and print a grid of raw values, to check the mapping */
        static ID3D11Texture2D *stg;
        static UINT sw, sh;
        if (!stg || sw != W || sh != H) {
            D3D11_TEXTURE2D_DESC td;
            if (stg) { ID3D11Texture2D_Release(stg); stg = NULL; }
            memset(&td, 0, sizeof td);
            td.Width = sw = W; td.Height = sh = H; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R24G8_TYPELESS; td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &stg)))
                stg = NULL;
        }
        if (stg) {
            D3D11_MAPPED_SUBRESOURCE mp;
            ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)stg, (ID3D11Resource *)z->tex);
            if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &mp))) {
                static const float fx[7] = { 0.1f, 0.25f, 0.4f, 0.5f, 0.6f, 0.75f, 0.9f }, fy[5] = { 0.2f, 0.4f, 0.5f, 0.6f, 0.8f };
                int ix, iy;
                fprintf(stderr, "[AO] depth grid (raw 24-bit / 16777215 -> view depth w with A %.5f B %.5f), %ux%u, tan %.3f %.3f:\n", (double)s_ao_A, (double)s_ao_B, W, H, (double)s_plx_tan_h, (double)s_plx_tan_v);
                for (iy = 0; iy < 5; iy++) {
                    char line[400];
                    int o = 0;
                    for (ix = 0; ix < 7; ix++) {
                        const uint32_t *row = (const uint32_t *)((const uint8_t *)mp.pData + (size_t)(UINT)(fy[iy] * (float)H) * mp.RowPitch);
                        uint32_t raw = row[(UINT)(fx[ix] * (float)W)] & 0xFFFFFFu;
                        float d = (float)raw / 16777215.0f, e = d - s_ao_A;
                        o += snprintf(line + o, sizeof line - (size_t)o, " %10.8f(%7.2f)", (double)d, e < -1e-7f ? (double)(s_ao_B / e) : -1.0);
                    }
                    fprintf(stderr, "[AO]  y%.1f:%s\n", (double)fy[iy], line);
                }
                ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)stg, 0);
            }
        }
    }
    memset(&cb, 0, sizeof cb);
    cb.p0[0] = s_ao_A; cb.p0[1] = s_ao_B; cb.p0[2] = s_plx_tan_h; cb.p0[3] = s_plx_tan_v;
    cb.p1[0] = e_rad > 0.0f ? e_rad : lvl[lv].radius;
    cb.p1[1] = e_str > 0.0f ? e_str : lvl[lv].strength;
    cb.p1[2] = fade;
    cb.p1[3] = (float)dbg;
    cb.p2[0] = (float)W; cb.p2[1] = (float)H; cb.p2[2] = (float)w2; cb.p2[3] = (float)h2;
    cb.p3[0] = (float)lvl[lv].n;
    if (e_sps < 0.0f) {
        const char *a = getenv("RECOMP_SPEC_STRENGTH"), *b = getenv("RECOMP_SPEC_POWER"), *d = getenv("RECOMP_SPEC_DEBUG");
        e_sps = a ? (float)atof(a) : 0.0f;
        e_spp = b ? (float)atof(b) : 0.0f;
        sdbg = d ? atoi(d) : 0;
        {   const char *g = getenv("RECOMP_GLOSS_DEBUG"); gdbg = g ? atoi(g) : 0; }
    }
    if (sp > 0) {   /* sun shine: strength and lobe power per level, the light is the contact shadows' world light (p4 below) */
        cb.p3[1] = e_sps > 0.0f ? e_sps : spl[sp].strength;
        cb.p3[2] = e_spp > 1.0f ? e_spp : spl[sp].power;
        cb.p3[3] = 28.0f;
        cb.p4[0] = s_cs_view[0]; cb.p4[1] = s_cs_view[1]; cb.p4[2] = s_cs_view[2];
        if (sdbg > 0)
            cb.p1[3] = 3.0f;
        if (gdbg > 0)
            cb.p1[3] = 4.0f;
    }
    if (cs > 0) {   /* contact shadows: toward the light, from the weapon lighting's light (x right, y up as the picture shows it); kept mostly overhead and sideways, a sun in the picture is not a reliable depth */
        static float e_cl = -1.0f, e_cst = -1.0f;
        if (e_cl < 0.0f) {
            const char *r = getenv("RECOMP_CS_REACH"), *t = getenv("RECOMP_CS_STRENGTH");
            e_cl = r ? (float)atof(r) : 0.0f;
            e_cst = t ? (float)atof(t) : 0.0f;
        }
        cb.p4[0] = s_cs_view[0]; cb.p4[1] = s_cs_view[1]; cb.p4[2] = s_cs_view[2]; cb.p4[3] = 48.0f;     /* at most 48 samples; the shader takes one every ~2.5 px of the ray's screen length */
        cb.p5[3] = (float)H * (cs == 1 ? 0.04f : cs == 2 ? 0.07f : 0.11f);   /* the longest shadow on the screen, pixels */
        cb.p5[0] = e_cl > 0.0f ? e_cl : csl[cs].reach;
        cb.p5[1] = e_cst > 0.0f ? e_cst : csl[cs].strength;
        cb.p5[2] = csl[cs].thick;
        wr_contact_candidates(&cb);
    }
    if (mb > 0) {   /* motion blur: shutter time over frame time, the longest blur, samples; the previous camera goes in p12..p14. No blur on the first frame, after a gap, or on a cut (the camera jumped) */
        static const float shut[5] = { 0.0f, 0.003f, 0.005f, 0.008f, 0.012f }, reach[5] = { 0.0f, 0.012f, 0.018f, 0.026f, 0.040f }, smp[5] = { 0.0f, 6.0f, 8.0f, 12.0f, 16.0f };
        static LARGE_INTEGER fq;
        LARGE_INTEGER nw;
        double dt = 0.0;
        float k = 0.0f, dmax = 0.0f, ej = 0.0f;
        int a, b;
        if (!fq.QuadPart) QueryPerformanceFrequency(&fq);
        QueryPerformanceCounter(&nw);
        if (mb_have && fq.QuadPart) dt = (double)(nw.QuadPart - mb_t.QuadPart) / (double)fq.QuadPart;
        for (a = 0; a < 3; a++) {
            for (b = 0; b < 3; b++) { float d = fabsf(s_cs_R[a][b] - mb_R[a][b]); if (d > dmax) dmax = d; }
            ej += fabsf(s_cs_eye[a] - mb_eye[a]);
        }
        if (mb_have && s_frame - mb_frame <= 2u && dt > 0.001 && dt < 0.12 && dmax < 0.5f && ej < 3.0f) {
            k = (float)(shut[mb] / dt);
            if (k > 4.0f) k = 4.0f;
        }
        cb.p15[0] = k; cb.p15[1] = (float)H * reach[mb]; cb.p15[2] = smp[mb]; cb.p15[3] = (float)H * 0.0025f;
        for (a = 0; a < 3; a++) {
            float *pr = a == 0 ? cb.p12 : a == 1 ? cb.p13 : cb.p14;
            pr[0] = mb_R[a][0]; pr[1] = mb_R[a][1]; pr[2] = mb_R[a][2]; pr[3] = mb_eye[a];
        }
        memcpy(mb_R, s_cs_R, sizeof mb_R);
        memcpy(mb_eye, s_cs_eye, sizeof mb_eye);
        mb_t = nw;
        mb_frame = s_frame;
        mb_have = 1;
    } else if (why != 3)        /* the sky-only run turns the blur off for itself: it must not forget the last camera, or the full pass never blurs */
        mb_have = 0;
    if (wetk > 0.0f || sk > 0 || mb > 0 || cb.cone[0][3]>0) {   /* camera axes also orient local projections */
        int r;
        for (r = 0; r < 3; r++) {
            float *pr = r == 0 ? cb.p6 : r == 1 ? cb.p7 : cb.p8;
            pr[0] = s_cs_R[r][0]; pr[1] = s_cs_R[r][1]; pr[2] = s_cs_R[r][2];
            pr[3] = s_cs_eye[r];
        }
    }
    if (sk > 0) {   /* the sky: seconds (the clouds drift), night from the picture's own sky unless RECOMP_SKY_NIGHT says 0 / 1, overcast = the rain, cloud cover per level, the moon */
        static int e_night = -2;
        if (e_night == -2) {
            const char *n = getenv("RECOMP_SKY_NIGHT");
            e_night = (n && *n) ? (atoi(n) ? 1 : 0) : -1;
        }
        { static int off = -1; if (off < 0) { const char *e = getenv("RECOMP_SKY_OFF"); off = e ? atoi(e) : 0; } s_sky_offm = off; cb.p9[2] = (float)(off | (g_gpu_sky_nomoon ? 2 : 0)); }
        cb.p10[0] = (float)fmod((double)GetTickCount64() * 0.001, 10000.0);
        cb.p10[1] = (float)e_night;
        if (skd>0 && e_night!=1) wr_sky_sun(&cb);
        cb.p10[2] = wetsky > 1.0f ? 1.0f : wetsky;
        cb.p10[3] = sk == 1 ? 0.30f : 0.55f;
        cb.p11[0] = 0.62f; cb.p11[1] = 0.62f; cb.p11[2] = 0.47f;      /* up and to one side: seen when the player looks up and about 45 degrees right of the map's +y; the shader normalises the frame */
        {
            float n = sqrtf(cb.p11[0] * cb.p11[0] + cb.p11[1] * cb.p11[1] + cb.p11[2] * cb.p11[2]);
            cb.p11[0] /= n; cb.p11[1] /= n; cb.p11[2] /= n;
        }
        cb.p11[3] = 0.075f;
    }
    if (wetk > 0.0f) {   /* the wet world: how wet, how dark, how bright the sky it mirrors */
        cb.p9[0] = wetk;
        cb.p9[1] = 0.26f * (wetk > 1.0f ? 1.0f : wetk);
        cb.p9[2] = 0.30f;
        cb.p9[3] = (float)fmod(s_wpn_now_s, 10000.0);
    }
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_ao_cb, 0, NULL, &cb, 0, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_ao_vs, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_ao_cb);
    vp.TopLeftX = 0; vp.TopLeftY = 0; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    if (ao_any) {
    /* 1: the raw term, half resolution */
    gp_set(GP_AO);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_ao_rtv[0], NULL);
    vp.Width = (float)w2; vp.Height = (float)h2;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_off, NULL, 0xFFFFFFFFu);
    srv2[0] = z->srv; srv2[1] = NULL;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 2, srv2);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[0], NULL, 0);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    /* 2: the blur into the second target */
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_ao_rtv[1], NULL);
    srv2[0] = z->srv; srv2[1] = s_ao_srv[0];
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 2, srv2);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[1], NULL, 0);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    gp_set(GP_AO_OVER);
    /* 3: over the scene, full resolution (pixels marked "drawn without depth" are left alone: see AO_NOSHADE_BIT) */
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, nomark ? NULL : z->dsv_ro);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, nomark ? NULL : s_ao_dss_skip, AO_NOSHADE_BIT);
    vp.Width = (float)W; vp.Height = (float)H;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, (dbg > 0 || (sp > 0 && (sdbg > 0 || gdbg > 0))) ? s_ao_bs_off : s_ao_bs_mul, NULL, 0xFFFFFFFFu);
    srv2[0] = z->srv; srv2[1] = s_ao_srv[1];
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 2, srv2);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[2], NULL, 0);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    }
    if ((sp > 0 || wetk > 0.0f) && dbg <= 0) {   gp_set(GP_SHINE); /* 4: the shine (and the wet glaze and ripples), added over the (now darkened) scene (debug: written alone); it reads a copy of the scene to know which surfaces are lit */
        ID3D11ShaderResourceView *scv = scratch_copy(s);
        scv_keep = scv;
        if (scv) {
            ID3D11ShaderResourceView *srv3[4];
            srv3[0] = z->srv; srv3[1] = s_ao_srv[1]; srv3[2] = scv;
            srv3[3] = (s_gl_srv && s_gl_w == W && s_gl_h == H) ? s_gl_srv : NULL;
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, nomark ? NULL : z->dsv_ro);
            ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, nomark ? NULL : s_ao_dss_skip, AO_NOSHADE_BIT);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, (sdbg > 0 || gdbg > 0) ? s_ao_bs_off : s_ao_bs_mul2, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 4, srv3);
            ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[3], NULL, 0);
            ID3D11DeviceContext_Draw(s_ctx, 3, 0);
            srv3[0] = srv3[1] = srv3[2] = srv3[3] = NULL;
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 4, srv3);
            if (s_gl_rtv) {   /* the next frame starts with no gloss anywhere */
                static const float zero[4] = { 0, 0, 0, 0 };
                ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_gl_rtv, zero);
            }
        }
    }
    if (xl > 0 && dbg <= 0 && s_xl_cb) {   gp_set(GP_XLIGHT); /* 4b: the explosion light, added over the finished world (reads the depth and a copy of the scene: the surface colour carries the light) */
        ID3D11ShaderResourceView *scv = scv_keep ? scv_keep : scratch_copy(s);
        if (scv) {
            static const float lvk[4] = { 0.0f, 0.6f, 1.0f, 1.6f };
            ID3D11ShaderResourceView *srv3[3];
            XlCB xb;
            ULONGLONG now = GetTickCount64();
            int i, n = 0;
            memset(&xb, 0, sizeof xb);
            for (i = 0; i < XL_MAX; i++) {
                float age, env, d[3], v[3];
                int j;
                if (!s_xl[i].on)
                    continue;
                age = (float)(now - s_xl[i].t0) * 0.001f;
                if (age > s_xl[i].life)
                    continue;
                env = age < 0.04f ? age / 0.04f : expf(-(age - 0.04f) * 3.2f / (s_xl[i].life > 0.2f ? s_xl[i].life : 0.2f) * 1.1f);   /* a sharp rise, then a fade that reaches about nothing at the end of its life */
                env *= 1.0f + 0.12f * sinf(age * 47.0f);                  /* a little fire flicker */
                for (j = 0; j < 3; j++)
                    d[j] = s_xl[i].pos[j] - s_cs_eye[j];
                for (j = 0; j < 3; j++)
                    v[j] = d[0] * s_cs_R[0][j] + d[1] * s_cs_R[1][j] + d[2] * s_cs_R[2][j];
                {
                    static float lift = -1.0f;
                    if (lift < 0.0f) { const char *e = getenv("RECOMP_XLIGHT_LIFT"); lift = e ? (float)atof(e) : 0.8f; }
                    xb.posq[n][0] = v[0]; xb.posq[n][1] = v[1]; xb.posq[n][2] = v[2]; xb.posq[n][3] = s_xl[i].anchor ? 1.0f : 0.0f;
                    for (j = 0; j < 3; j++)
                        v[j] += lift * s_cs_R[2][j];
                }
                xb.pos[n][0] = v[0]; xb.pos[n][1] = v[1]; xb.pos[n][2] = v[2]; xb.pos[n][3] = s_xl[i].radius;
                for (j = 0; j < 3; j++)
                    xb.col[n][j] = s_xl[i].col[j] * s_xl[i].peak * lvk[xl] * env;
                n++;
            }
            if (n > 0) {
                xb.cnt[0] = (float)n;
                xb.up[0] = s_cs_R[2][0]; xb.up[1] = s_cs_R[2][1]; xb.up[2] = s_cs_R[2][2];
                {
                    static int dbgx = -1;
                    if (dbgx < 0) { const char *e = getenv("RECOMP_XLIGHT_DEBUG"); dbgx = (e && atoi(e)) ? 1 : 0; }
                    xb.cnt[1] = (float)dbgx;
                    if (s_xl_ran < 12u || s_xl_ran % 120u == 0)
                        fprintf(stderr, "[XLIGHT] pass %u: %d light(s), view pos %.1f %.1f %.1f radius %.1f colour %.2f %.2f %.2f, camera eye %.1f %.1f %.1f, tan %.3f %.3f, debug %d\n", s_xl_ran, n, (double)xb.posq[0][0], (double)xb.posq[0][1], (double)xb.posq[0][2], (double)xb.pos[0][3], (double)xb.col[0][0], (double)xb.col[0][1], (double)xb.col[0][2], (double)s_cs_eye[0], (double)s_cs_eye[1], (double)s_cs_eye[2], (double)s_plx_tan_h, (double)s_plx_tan_v, dbgx);
                }
                ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_xl_cb, 0, NULL, &xb, 0, 0);
                ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 2, 1, &s_xl_cb);
                srv3[0] = z->srv; srv3[1] = NULL; srv3[2] = scv;
                ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, nomark ? NULL : z->dsv_ro);
                ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, nomark ? NULL : s_ao_dss_skip, AO_NOSHADE_BIT);
                vp.Width = (float)W; vp.Height = (float)H;
                ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
                ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_mul2, NULL, 0xFFFFFFFFu);
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 3, srv3);
                ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[7], NULL, 0);
                ID3D11DeviceContext_Draw(s_ctx, 3, 0);
                srv3[0] = srv3[1] = srv3[2] = NULL;
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 3, srv3);
                s_xl_ran++;
            }
            scv_keep = scv;
        }
    }
    if (sk > 0 && dbg <= 0 && (why == 3 || s_sky_done != s_frame) && sky_init()) {   /* 5: the sky: clouds, moon and stars over the pixels no draw touched; reads the depth (where is sky) and a copy of the scene (how bright it is: day or night) */
        ID3D11ShaderResourceView *scv = scv_keep ? scv_keep : scratch_copy(s);
        s_sky_try++;
        gp_set(GP_SKY);
        if (scv) {
            ID3D11ShaderResourceView *srv8[8];
            int yc = s_sky_yi, yp = 1 - s_sky_yi;
            memset(srv8, 0, sizeof srv8);
            /* 5a: the sky's average brightness, one pixel, eased into last frame's value */
            srv8[0] = z->srv; srv8[2] = scv; srv8[7] = s_sky_ys[yp];
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_sky_yr[yc], NULL);
            vp.Width = 1.0f; vp.Height = 1.0f;
            ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_off, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 8, srv8);
            ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[5], NULL, 0);
            ID3D11DeviceContext_Draw(s_ctx, 3, 0);
            /* Original sky -> solar disc -> far planes -> clouds -> near planes. */
            if (skd>0 && cb.solar[3]>0 && !(s_sky_offm & 48)) {
                ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
                vp.Width=(float)W; vp.Height=(float)H;
                ID3D11DeviceContext_RSSetViewports(s_ctx,1,&vp);
                ID3D11DeviceContext_OMSetBlendState(s_ctx,s_ao_bs_over,NULL,0xFFFFFFFFu);
                ID3D11DeviceContext_PSSetShader(s_ctx,s_ao_ps[8],NULL,0);
                ID3D11DeviceContext_Draw(s_ctx,3,0);
            }
            if (PL_ON) {                    /* 5a2: the far formations first, so the clouds drawn next pass over them (they fly behind the clouds) */
                gp_set(GP_PLANES);
                planes_draw(s, z, W, H, s_sky_ys[yc], 0);
                gp_set(GP_SKY);
                ID3D11DeviceContext_RSSetState(s_ctx, NULL);
                ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
                ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
                ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ID3D11DeviceContext_VSSetShader(s_ctx, s_ao_vs, NULL, 0);
            }
            /* 5b: the pictures over the sky pixels */
            srv8[7] = s_sky_ys[yc];
            srv8[4] = s_sky_srv[0]; srv8[5] = s_sky_srv[1]; srv8[6] = s_sky_srv[2];
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
            vp.Width = (float)W; vp.Height = (float)H;
            ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_over, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 8, srv8);
            ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_sky_smp);
            ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[4], NULL, 0);
            if (skd > 0 && !(s_sky_offm & 32))         /* RECOMP_SKY_OFF bit 32 (rings hunt): everything but the last draw */
                ID3D11DeviceContext_Draw(s_ctx, 3, 0);
            memset(srv8, 0, sizeof srv8);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 8, srv8);
            if (PL_ON)                      /* 5c: the planes, explosions and tracers (nothing is drawn when none is on screen) */
                { gp_set(GP_PLANES); planes_draw(s, z, W, H, s_sky_ys[yc], 1); gp_set(GP_SKY); }
            {   /* [SKYY] flicker hunt, RECOMP_SKY_FLICKER=1 (a stall every frame): the smoothed sky brightness this frame, min / max / jumps over 120 frames */
                static int on = -1;
                static ID3D11Texture2D *stg;
                static float mn = 9.0f, mx = -9.0f, py = -1.0f;
                static unsigned jumps, cnt, bad, novalid;
                if (on < 0) { const char *e = getenv("RECOMP_SKY_FLICKER"); on = (e && atoi(e)) ? 1 : 0; }
                static float vlo[11], vhi[11];
                if (on > 0) {
                    D3D11_MAPPED_SUBRESOURCE mp;
                    {   /* the sky's camera inputs: min / max over the 120 passes (a still camera should show none) */
                        float v[11];
                        int k;
                        for (k = 0; k < 9; k++) v[k] = s_cs_R[k / 3][k % 3];
                        v[9] = s_plx_tan_h; v[10] = s_plx_tan_v;
                        for (k = 0; k < 11; k++) {
                            if (cnt == 0) vlo[k] = vhi[k] = v[k];
                            if (v[k] < vlo[k]) vlo[k] = v[k];
                            if (v[k] > vhi[k]) vhi[k] = v[k];
                        }
                    }
                    if (!stg) {
                        D3D11_TEXTURE2D_DESC td;
                        memset(&td, 0, sizeof td);
                        ID3D11Texture2D_GetDesc(s_sky_yt[yc], &td);
                        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
                        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &stg))) stg = NULL;
                    }
                    if (stg) {
                        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)stg, (ID3D11Resource *)s_sky_yt[yc]);
                        if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &mp))) {
                            uint16_t hx = ((const uint16_t *)mp.pData)[0];
                            uint32_t ex = (hx >> 10) & 31u, mt = hx & 1023u;
                            float y = ex == 0 ? (float)mt / 1024.0f * 6.1035e-5f : ldexpf(1.0f + (float)mt / 1024.0f, (int)ex - 15);
                            if (py >= 0.0f && fabsf(y - py) > 0.02f) jumps++;
                            if (y < 0.0f || y > 4.0f) bad++;
                            { uint16_t hv = ((const uint16_t *)mp.pData)[1]; if (!((hv >> 10) & 31u)) novalid++; }
                            py = y; if (y < mn) mn = y; if (y > mx) mx = y;
                            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)stg, 0);
                        }
                    }
                    if (++cnt >= 120u) {
                        fprintf(stderr, "[SKYY] 120 sky passes: smoothed brightness min %.4f max %.4f, jumps over 0.02: %u, passes with no sky measured yet: %u\n", (double)mn, (double)mx, jumps, novalid);
                        fprintf(stderr, "[SKYY] camera spread (max-min): R %.4f %.4f %.4f | %.4f %.4f %.4f | %.4f %.4f %.4f  tan %.4f %.4f (tan now %.3f %.3f)\n",
                                (double)(vhi[0] - vlo[0]), (double)(vhi[1] - vlo[1]), (double)(vhi[2] - vlo[2]), (double)(vhi[3] - vlo[3]), (double)(vhi[4] - vlo[4]),
                                (double)(vhi[5] - vlo[5]), (double)(vhi[6] - vlo[6]), (double)(vhi[7] - vlo[7]), (double)(vhi[8] - vlo[8]),
                                (double)(vhi[9] - vlo[9]), (double)(vhi[10] - vlo[10]), (double)s_plx_tan_h, (double)s_plx_tan_v);
                        cnt = jumps = bad = novalid = 0; mn = 9.0f; mx = -9.0f;
                    }
                }
            }
            s_sky_yi = yp;
            s_sky_ran++;
            s_sky_why[why > 3 ? 3 : why]++;
            s_sky_done = s_frame;
            s_sky_trig = s_ao_draws;
            {   /* [SKYDIAG] flicker hunt: the camera rotation the sky is drawn with, jumping between frames, and how many world draws came before the pass */
                static float pr[9];
                static int plogged;
                float dmax = 0.0f;
                int a, b;
                for (a = 0; a < 3; a++)
                    for (b = 0; b < 3; b++) {
                        float d = fabsf(s_cs_R[a][b] - pr[a * 3 + b]);
                        if (d > dmax) dmax = d;
                        pr[a * 3 + b] = s_cs_R[a][b];
                    }
                if (dmax > 0.05f && plogged < 150) {
                    plogged++;
                    fprintf(stderr, "[SKYDIAG] frame %u why %d: camera rotation changed by %.3f since the last sky pass, world draws so far %u\n", s_frame, why, (double)dmax, s_ao_draws);
                }
            }
        }
    }
    if (mb > 0 && cb.p15[0] > 0.0f && dbg <= 0) {   gp_set(GP_MBLUR); /* 6: motion blur, last of all: a fresh copy of the finished world picture, rebuilt into the scene (blend off) */
        ID3D11ShaderResourceView *scv = scratch_copy(s);
        if (scv) {
            ID3D11ShaderResourceView *srv3[3];
            srv3[0] = z->srv; srv3[1] = NULL; srv3[2] = scv;
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
            vp.Width = (float)W; vp.Height = (float)H;
            ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_off, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 3, srv3);
            ID3D11DeviceContext_PSSetShader(s_ctx, s_ao_ps[6], NULL, 0);
            ID3D11DeviceContext_Draw(s_ctx, 3, 0);
            srv3[0] = srv3[1] = srv3[2] = NULL;
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 3, srv3);
        }
    }
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 2, nosrv);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    if (why != 3 && s_ao_marked && z->dsv) {   /* the marks served this run; a depth clear usually wipes them anyway, a frame with no clear must not carry them over */
        ID3D11DeviceContext_ClearDepthStencilView(s_ctx, z->dsv, D3D11_CLEAR_STENCIL, 1.0f, 0);
        s_ao_marked = 0;
    }
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    bind_forget();
    s->dirty = 1;
    gtr_event(2u, (uint32_t)why);
    if (why == 3)
        return;                                   /* the early sky-only run: the AO passes' own trigger is still to come */
    s_ao_done = s_frame;
    s_ao_ran++;
    s_ao_by[why ? 1 : 0]++;
    if (cb.cone[0][3]>0) {
        static unsigned passes;
        if (++passes==1 || passes%600==0)
            fprintf(stderr,"[LOCAL_CONTACT] pass %u, candidates %d, quality %d, player %d, soldiers %d\n",passes,1+(cb.cone[3][3]>0),cs,
                    cb.caster[0][3]>0,(cb.caster[1][3]>0)+(cb.caster[2][3]>0)+(cb.caster[3][3]>0));
    }
}

/* ---- SCREEN FILTER (film grain, newsreel, bleach bypass, steel blue, vignette, chromatic aberration) -------------------------------------------
 * One full-screen pass over the finished world AND the gun (the HUD is drawn after it, so it stays clean): a fresh copy of the scene target is
 * read and the filtered picture is written back (blend off). The numbers come from screen_filter.c (sf_gpu_consts), the same table the F1
 * preview uses; the maths below is mirrored by sf_render_preview there, keep the two in step. No frame jitter on purpose (aiming). */
static const char k_sf_hlsl[] =
"cbuffer SFC : register(b1) {\n"
"  float4 q0;   /* grain, grain size, grain colour, desaturate */\n"
"  float4 q1;   /* contrast, bleach, vignette, chromatic aberration */\n"
"  float4 q2;   /* shadow tone xyz, flicker */\n"
"  float4 q3;   /* highlight tone xyz, dust */\n"
"  float4 q4;   /* width, height, seed, brightness */\n"
"};\n"
"Texture2D<float4> sc : register(t0);\n"
"SamplerState sm : register(s0);\n"
"void vs(uint id : SV_VertexID, out float4 p : SV_Position) {\n"
"  float2 q = float2((id << 1) & 2, id & 2);\n"
"  p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1);\n"
"}\n"
"uint hu(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }\n"
"float hf(uint a, uint b, uint c) { return float(hu(a * 0x9E3779B1u ^ hu(b * 0x85EBCA6Bu + hu(c + 0x27D4EB2Fu))) >> 8) * (1.0 / 16777216.0); }\n"
"float gn(float2 p, uint seed, uint ch) {\n"
"  float2 f = p - 0.5, i0 = floor(f), t = f - i0;\n"
"  uint x0 = uint(int(i0.x)), y0 = uint(int(i0.y)), s = seed * 4u + ch;\n"
"  t = t * t * (3.0 - 2.0 * t);\n"
"  float a = hf(x0, y0, s), b = hf(x0 + 1u, y0, s), c = hf(x0, y0 + 1u, s), d = hf(x0 + 1u, y0 + 1u, s);\n"
"  return (lerp(lerp(a, b, t.x), lerp(c, d, t.x), t.y) - 0.5) * 2.0;\n"
"}\n"
"float4 ps(float4 sp : SV_Position) : SV_Target {\n"
"  float W = q4.x, H = q4.y;\n"
"  float2 uv = sp.xy / float2(W, H);\n"
"  uint seed = uint(q4.z);\n"
"  float4 s0 = sc.SampleLevel(sm, uv, 0);\n"
"  float3 c = s0.rgb;\n"
"  float aspect = W / H, hs = H / 1080.0;\n"
"  if (q1.w > 0.0) {\n"
"    float2 e2 = (uv - 0.5) * 2.0;\n"
"    float r2 = dot(e2, e2);\n"
"    float2 o = e2 * r2 * q1.w * 0.5;\n"
"    c.r = sc.SampleLevel(sm, uv + o, 0).r;\n"
"    c.b = sc.SampleLevel(sm, uv - o, 0).b;\n"
"  }\n"
"  float l = dot(c, float3(0.299, 0.587, 0.114));\n"
"  c = lerp(c, float3(l, l, l), q0.w);\n"
"  c = (c - 0.3) * q1.x + 0.3 + q4.w;\n"
"  if (q1.y > 0.0) {\n"
"    float3 cc = saturate(c);\n"
"    float3 ov = (cc < 0.5) ? 2.0 * cc * l : 1.0 - 2.0 * (1.0 - cc) * (1.0 - l);\n"
"    c = lerp(c, ov, q1.y);\n"
"  }\n"
"  l = saturate(dot(c, float3(0.299, 0.587, 0.114)));\n"
"  c += lerp(q2.xyz, q3.xyz, l);\n"
"  if (q0.x > 0.0) {\n"
"    float gs = max(1.0, q0.y * hs);\n"
"    float2 g = sp.xy / gs;\n"
"    float wl = 2.0 * l - 1.0, wt = 0.45 + 0.55 * (1.0 - wl * wl);\n"
"    float n0 = gn(g, seed, 0u);\n"
"    float3 nc = float3(gn(g, seed, 1u), gn(g, seed, 2u), gn(g, seed, 3u));\n"
"    c += q0.x * wt * (n0 * (1.0 - q0.z) + nc * q0.z);\n"
"  }\n"
"  if (q2.w > 0.0)\n"
"    c *= 1.0 + q2.w * (hf(seed, 0u, 777u) - 0.5) * 2.0;\n"
"  if (q3.w > 0.0) {\n"
"    float d = 0.0;\n"
"    [unroll] for (uint i = 0u; i < 2u; i++) {\n"
"      if (hf(seed, i, 901u) < 0.55) {\n"
"        float sx = hf(seed, i, 902u), sw = 0.5 * max(1.0, 0.0011 * W), y0 = hf(seed, i, 903u) * 0.5, y1 = y0 + 0.4 + 0.6 * hf(seed, i, 904u) * 0.5;\n"
"        float dx = abs(uv.x - sx) * W;\n"
"        if (uv.y > y0 && uv.y < y1 && dx < sw) d += 0.22 * (1.0 - dx / sw);\n"
"      }\n"
"    }\n"
"    [unroll] for (uint j = 0u; j < 6u; j++) {\n"
"      if (hf(seed, j, 912u) < 0.7) {\n"
"        float2 pp = float2(hf(seed, j, 910u), hf(seed, j, 911u));\n"
"        float r = H * (0.0015 + 0.004 * hf(seed, j, 913u));\n"
"        float2 dv = (uv - pp) * float2(W, H);\n"
"        float dd = length(dv);\n"
"        if (dd < r) { float m = 1.0 - dd / r; d += ((hf(seed, j, 914u) < 0.5) ? -1.0 : 1.0) * 0.35 * m * m; }\n"
"      }\n"
"    }\n"
"    c += d * q3.w;\n"
"  }\n"
"  if (q1.z > 0.0) {\n"
"    float2 e = float2((uv.x - 0.5) * aspect, uv.y - 0.5);\n"
"    float r = length(e) / (0.5 * sqrt(aspect * aspect + 1.0));\n"
"    float t = saturate((r - 0.28) / 0.77);\n"
"    c *= 1.0 - q1.z * t * t * (3.0 - 2.0 * t);\n"
"  }\n"
"  return float4(saturate(c), s0.a);\n"
"}\n";

static ID3D11VertexShader *s_sf_vs;
static ID3D11PixelShader *s_sf_ps;
static ID3D11Buffer *s_sf_cb;
static ID3D11SamplerState *s_sf_smp;
static int s_sf_state;                              /* 0 not made, 1 ready, -1 failed */
static uint32_t s_sf_done;                          /* the frame the filter last ran in */
static uint32_t s_sf_ran, s_sf_skip[4];

static int sf_init(void)
{
    ID3DBlob *b = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_SAMPLER_DESC sd;
    HRESULT hr;
    if (s_sf_state)
        return s_sf_state > 0;
    s_sf_state = -1;
    hr = fxc_compile(k_sf_hlsl, sizeof k_sf_hlsl - 1, "nv2a_sf", NULL, NULL, "vs", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[FILTER] vs compile failed (0x%08lX)\n%s\n", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    hr = ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_sf_vs);
    ID3D10Blob_Release(b);
    if (FAILED(hr))
        return 0;
    b = NULL; err = NULL;
    hr = fxc_compile(k_sf_hlsl, sizeof k_sf_hlsl - 1, "nv2a_sf", NULL, NULL, "ps", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[FILTER] ps compile failed (0x%08lX)\n%s\n", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_sf_ps);
    ID3D10Blob_Release(b);
    if (FAILED(hr))
        return 0;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 80;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_sf_cb)))
        return 0;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &s_sf_smp)))
        return 0;
    s_sf_state = 1;
    return 1;
}

int nv2a_gpu_filter_active(void) { return (g_gpu_filter > 0 || lens_water_active()) && s_on > 0; }

static void filter_run(void)
{
    GpuSurf *s = s_ao_s;
    float cb[20];
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *scv, *nosrv = NULL;
    UINT W, H;
    if (g_gpu_filter <= 0 || s_on <= 0 || s_sf_done == s_frame)
        return;
    if (!s_ao_pframe || s_frame - s_ao_pframe > 600u) { s_sf_skip[0]++; return; }          /* no 3D view lately: a menu, a loading screen, a cutscene card */
    if (nv2a_gpu_world_view_age() > 30u) { s_sf_skip[1]++; return; }
    if (s_ao_draws < 20u) { s_sf_skip[2]++; return; }
    if (!s || !s->used || s->tex != s_ao_key_tex) { s_sf_skip[3]++; return; }
    if (!sf_init())
        return;
    W = SC_W(s->d.width);
    H = SC_H(s->d.height);
    scv = scratch_copy(s);
    if (!scv)
        return;
    sf_gpu_consts(g_gpu_filter, g_gpu_filter_str, cb);
    cb[16] = (float)W;
    cb[17] = (float)H;
    cb[18] = (float)((uint32_t)(s_wpn_now_s * 24.0) % 1000000u);    /* the grain changes 24 times a second, like a film, whatever the frame rate */
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_sf_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_sf_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_sf_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_sf_cb);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_sf_smp);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &scv);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
    vp.TopLeftX = 0; vp.TopLeftY = 0; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    vp.Width = (float)W; vp.Height = (float)H;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_off ? s_ao_bs_off : NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    bind_forget();
    s->dirty = 1;
    s_sf_done = s_frame;
    s_sf_ran++;
}

/* ---- WATER ON THE LENS (rain drops, later blood) ---------------------------------------------------------------------------------------------
 * lens_water.c keeps the drops in a small map (R, G = the surface slope, B = thickness, A = soft coverage). One full-screen pass reads a fresh
 * copy of the finished world and gun, thresholds the coverage (neighbouring drops fuse), and shows the picture bent through each drop: the
 * view flipped as in a real bead, a dark upper rim, a bright lower rim, a small highlight, a faint shadow under it. Runs before the filter
 * and before the HUD, only while there is water on the glass. The numbers are the ones of the interactive preview. */
extern float lens_water_fog(void);
extern int lens_water_param_get(int i);
static const char k_lw_hlsl[] =
"cbuffer LWC : register(b1) {\n"
"  float4 c0;   /* width, height, refraction, highlight */\n"
"  float4 c1;   /* edge darkening, shadow */\n"
"  float4 c2;   /* clear radius, screen rain enabled, condensation */\n"
"  float4 c3;   /* x: 1 = the gun's own drops are on (map t2, gun mask from the depth plane t3), y: their refraction */\n"
"};\n"
"Texture2D<float4> sc : register(t0);\n"
"Texture2D<float4> mp : register(t1);\n"
"Texture2D<float4> wm : register(t2);\n"
"Texture2D<float> zp : register(t3);\n"
"Texture2D<float4> defocus : register(t4);\n"
"SamplerState sm : register(s0);\n"
"void vs(uint id : SV_VertexID, out float4 p : SV_Position) {\n"
"  float2 q = float2((id << 1) & 2, id & 2);\n"
"  p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1);\n"
"}\n"
"float2 mir(float2 p) { return abs(p - 2.0 * floor((p + 1.0) * 0.5)); }\n"
"/* the picture seen through one map's drops: base = what is under them, cl = how much of this pixel they may touch */\n"
"float3 taps(float2 p, float2 r) {\n"
"  float2 q = float2(-r.y*c0.y/c0.x, r.x*c0.x/c0.y);\n"
"  return sc.SampleLevel(sm, mir(p+r), 0).rgb + sc.SampleLevel(sm, mir(p-r), 0).rgb\n"
"       + sc.SampleLevel(sm, mir(p+q), 0).rgb + sc.SampleLevel(sm, mir(p-q), 0).rgb;\n"
"}\n"
"float3 shade(Texture2D<float4> map, float2 uv, float cl, float3 base, float refr, bool lens) {\n"
"  float hi = c0.w, edge = c1.x, shd = c1.y;\n"
"  float4 m = map.SampleLevel(sm, uv, 0);\n"
"  float a = saturate((m.a - 0.25) * 14.0) * cl;\n"
"  float2 so = float2(0.0012, 0.0034) * shd * 1.6;\n"
"  float4 m2 = map.SampleLevel(sm, uv - so, 0);\n"
"  float a2 = saturate((m2.a - 0.25) * 14.0) * cl;\n"
"  float sd = saturate(a2 - a) * 0.5 * min(shd, 1.0) * (0.25 + 0.75 * smoothstep(0.0, 0.45, m2.b));\n"
"  if (a <= 0.0 && sd <= 0.0) return base;\n"
"  float2 o = (m.rg - 0.5) * 2.0;\n"
"  float d = m.b;\n"
"  float mag = refr * (0.45 + 0.55 * d);\n"
"  float2 off = -o * mag;\n"
"  off.x *= c0.y / c0.x;\n"
"  float2 p = uv + off;\n"
"  float3 t = sc.SampleLevel(sm, mir(p), 0).rgb;\n"
"  [branch] if (lens && a > 0.0 && c3.z > 0) {\n"
"    float3 soft = defocus.SampleLevel(sm, mir(p), (c3.z-1)*0.6).rgb;\n"
"    t = lerp(t, soft, saturate(c3.z*0.5));\n"
"  }\n"
"  float z = sqrt(max(0.0, 1.0 - dot(o, o)));\n"
"  float3 n = normalize(float3(o, z + 0.12));\n"
"  float3 L = normalize(float3(-0.5, -0.6, 0.65));\n"
"  float3 H = normalize(L + float3(0.0, 0.0, 1.0));\n"
"  float big = smoothstep(0.0, 0.5, d);\n"
"  float sp1 = pow(max(dot(n, H), 0.0), 90.0);\n"
"  float sp2 = pow(max(dot(n, normalize(float3(0.55, 0.5, 0.6) + float3(0.0, 0.0, 1.0))), 0.0), 30.0) * 0.25;\n"
"  float rim = pow(1.0 - z, 2.0);\n"
"  float up = saturate(-o.y * 1.2 + 0.2), dn = saturate(o.y * 1.2 + 0.2);\n"
"  t *= 1.0 - edge * rim * (0.2 + 0.8 * up) * (0.35 + 0.65 * big);\n"
"  t += t * rim * dn * 0.9;\n"
"  t += float3(0.82, 0.9, 1.0) * rim * rim * dn * 0.18 * hi * big;\n"
"  t *= 1.05;\n"
"  t += float3(1, 1, 1) * (sp1 * hi * (0.4 + 0.6 * d) + sp2 * hi * 0.4 * big);\n"
"  float3 col = lerp(base, t, a);\n"
"  return col * (1.0 - sd);\n"
"}\n"
"/* the gun: what was drawn after the weapon pass's depth clear (the plane reads 1 elsewhere); five taps give the edge a soft pixel */\n"
"float gunmask(float2 uv) {\n"
"  uint zw, zh; zp.GetDimensions(zw, zh);\n"
"  int2 p = int2(uv * float2(zw, zh));\n"
"  float s = (zp.Load(int3(p, 0)) < 0.99999 ? 1.0 : 0.0) + (zp.Load(int3(p + int2(1, 0), 0)) < 0.99999 ? 0.5 : 0.0) + (zp.Load(int3(p - int2(1, 0), 0)) < 0.99999 ? 0.5 : 0.0)\n"
"          + (zp.Load(int3(p + int2(0, 1), 0)) < 0.99999 ? 0.5 : 0.0) + (zp.Load(int3(p - int2(0, 1), 0)) < 0.99999 ? 0.5 : 0.0);\n"
"  return saturate((s - 1.2) * 0.9);\n"
"}\n"
"float4 ps(float4 sp : SV_Position) : SV_Target {\n"
"  float2 uv = sp.xy / c0.xy;\n"
"  [branch] if (c3.w > 0) {\n"
"    float2 stepUV = 1.0 / float2(256,144);\n"
"    return float4(taps(sp.xy*stepUV, stepUV*0.25)*0.25,1);\n"
"  }\n"
"  float4 s0 = sc.SampleLevel(sm, uv, 0);\n"
"  float3 col = s0.rgb;\n"
"  if (c3.x > 0.0) {\n"
"    float g = gunmask(uv);\n"
"    if (g > 0.0) col = shade(wm, uv, g, col, c3.y, false);\n"
"  }\n"
"  float cl = 1.0;\n"
"  if (c2.x > 0.0) cl = smoothstep(c2.x, c2.x * 1.12 + 0.004, length((sp.xy - 0.5 * c0.xy) / c0.y));\n"
"  if (c2.y > 0.0 && cl > 0.0) {\n"
"    float2 e = 1-smoothstep(0.0, max(c2.w,0.0001), min(uv,1-uv)*float2(c0.x/c0.y,1));\n"
"    float fog = (e.x+e.y-0.75*e.x*e.y)*cl*c2.z;\n"
"    [branch] if (fog > 0) {\n"
"      float3 diffuse = taps(uv, float2(c0.y/c0.x,1)*0.0016) * 0.25;\n"
"      col = lerp(col, lerp(diffuse,float3(0.76,0.82,0.86),0.24), saturate(fog*0.56));\n"
"    }\n"
"    col = shade(mp, uv, cl, col, c0.z, true);\n"
"  }\n"
"  return float4(saturate(col), s0.a);\n"
"}\n";

static ID3D11VertexShader *s_lw_vs;
static ID3D11PixelShader *s_lw_ps;
static ID3D11Buffer *s_lw_cb;
static ID3D11ShaderResourceView *s_lw_soft;
static ID3D11RenderTargetView *s_lw_down;
static ID3D11SamplerState *s_lw_smp;
static ID3D11Texture2D *s_lw_tex;
static ID3D11ShaderResourceView *s_lw_srv;
static ID3D11Texture2D *s_ww_tex;                    /* the gun's own drops (weapon_water.c) */
static ID3D11ShaderResourceView *s_ww_srv;
static int s_ww_w, s_ww_h;
static uint32_t s_ww_seq;
static volatile int s_wpn_lens = 1;                /* Weapon rain style: 1 Water lens (drops bent through the gun mask), 0 Classic (the shader's own beads and runners) */
static int s_lw_state, s_lw_w, s_lw_h;                /* shaders: 0 not made, 1 ready, -1 failed; the map texture's size */
static uint32_t s_lw_done, s_lw_seq, s_lw_ran;
static float s_lw_k[4] = { 0.34f, 1.0f, 0.6f, 0.6f };   /* refraction (fraction of the height), highlight, rim darkening, shadow */

static int lw_init(void)
{
    ID3DBlob *b = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_SAMPLER_DESC sd;
    HRESULT hr;
    if (s_lw_state)
        return s_lw_state > 0;
    s_lw_state = -1;
    hr = fxc_compile(k_lw_hlsl, sizeof k_lw_hlsl - 1, "nv2a_lw", NULL, NULL, "vs", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[LENS] vs compile failed (0x%08lX)\n%s\n", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    hr = ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_lw_vs);
    ID3D10Blob_Release(b);
    if (FAILED(hr))
        return 0;
    b = NULL; err = NULL;
    hr = fxc_compile(k_lw_hlsl, sizeof k_lw_hlsl - 1, "nv2a_lw", NULL, NULL, "ps", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[LENS] ps compile failed (0x%08lX)\n%s\n", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &s_lw_ps);
    ID3D10Blob_Release(b);
    if (FAILED(hr))
        return 0;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 64;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_lw_cb)))
        return 0;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &s_lw_smp)))
        return 0;
    {   /* tuning without a rebuild: RECOMP_LENS_K=refraction,highlight,rim,shadow */
        const char *e = getenv("RECOMP_LENS_K");
        if (e && *e)
            sscanf(e, "%f,%f,%f,%f", &s_lw_k[0], &s_lw_k[1], &s_lw_k[2], &s_lw_k[3]);
    }
    /* Filter the current scene before refraction magnifies the spacing between samples. */
    {
        D3D11_TEXTURE2D_DESC td = {0};
        ID3D11Texture2D *tex = NULL;
        td.Width = 256; td.Height = 144; td.MipLevels = 7; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &tex))) {
            if (SUCCEEDED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &s_lw_soft)))
                ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)tex, NULL, &s_lw_down);
            ID3D11Texture2D_Release(tex);
        }
    }
    s_lw_state = 1;
    return 1;
}

/* a map texture for one simulation (screen or gun), re-made when its size changes, filled when its sequence number changes; the caller holds the map's lock */
static int lw_upload(ID3D11Texture2D **tex, ID3D11ShaderResourceView **srv, int *tw, int *th, uint32_t *tseq, const uint8_t *map, int mw, int mh, uint32_t seq)
{
    int fresh = 0;
    if (!*tex || mw != *tw || mh != *th) {
        D3D11_TEXTURE2D_DESC td;
        if (*srv) { ID3D11ShaderResourceView_Release(*srv); *srv = NULL; }
        if (*tex) { ID3D11Texture2D_Release(*tex); *tex = NULL; }
        memset(&td, 0, sizeof td);
        td.Width = (UINT)mw;
        td.Height = (UINT)mh;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, tex))
            || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)*tex, NULL, srv))) {
            if (*tex) { ID3D11Texture2D_Release(*tex); *tex = NULL; }
            *srv = NULL;
            return 0;
        }
        *tw = mw;
        *th = mh;
        fresh = 1;
    }
    if (fresh || seq != *tseq) {
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)*tex, 0, NULL, map, (UINT)mw * 4u, 0);
        *tseq = seq;
    }
    return 1;
}

/* at_end: the weapon pass's end marker (the depth plane then holds the gun only, which is the gun's mask); 0 = the fallback before the first HUD draw (screen drops only) */
static void lens_run(int at_end)
{
    GpuSurf *s = s_ao_s;
    GpuDepth *z = s_ao_z;
    float cb[16];
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *scv, *srvs[4], *nosrv[4] = { NULL, NULL, NULL, NULL };
    const uint8_t *map;
    UINT W, H;
    int mw = 0, mh = 0, scr, gun;
    uint32_t seq = 0;
    scr = lens_water_active();
    gun = 0;                                                   /* the gun's drops are drawn on its own surface now (wpn_post): the screen-space gun pass stays off */
    if (s_on <= 0 || s_lw_done == s_frame || !(scr || gun))
        return;
    if (!s_ao_pframe || s_frame - s_ao_pframe > 600u)                                       /* no 3D view lately: a menu, a loading screen, a cutscene card */
        return;
    if (nv2a_gpu_world_view_age() > 30u || s_ao_draws < 20u)
        return;
    if (!s || !s->used || s->tex != s_ao_key_tex)
        return;
    if (!lw_init())
        return;
    W = SC_W(s->d.width);
    H = SC_H(s->d.height);
    if (scr) {
        lens_water_set_view((int)W, (int)H);
        map = lens_water_acquire(&mw, &mh, &seq);
        if (map) {
            if (!lw_upload(&s_lw_tex, &s_lw_srv, &s_lw_w, &s_lw_h, &s_lw_seq, map, mw, mh, seq))
                scr = 0;
            lens_water_release();
        } else
            scr = 0;
    }
    if (gun) {
        wpn_water_set_view((int)W, (int)H);
        map = wpn_water_acquire(&mw, &mh, &seq);
        if (map) {
            if (!lw_upload(&s_ww_tex, &s_ww_srv, &s_ww_w, &s_ww_h, &s_ww_seq, map, mw, mh, seq))
                gun = 0;
            wpn_water_release();
        } else
            gun = 0;
    }
    if (!scr && !gun)
        return;
    scv = scratch_copy(s);
    if (!scv)
        return;
    memset(cb, 0, sizeof cb);
    cb[0] = (float)W;
    cb[1] = (float)H;
    cb[2] = s_lw_k[0] * lens_water_bend_scale();
    cb[3] = s_lw_k[1] * lens_water_look(0);
    cb[4] = s_lw_k[2] * lens_water_look(1);
    cb[5] = s_lw_k[3] * lens_water_look(2);
    cb[8] = lens_water_circle();
    cb[9] = scr ? 1.0f : 0.0f;
    cb[11] = 0.028f * lens_water_param_get(10);
    cb[10] = cb[11] > 0 ? lens_water_fog() * 0.2f * lens_water_param_get(9) : 0;
    cb[14] = scr && s_lw_down ? (float)lens_water_param_get(11) : 0;
    cb[15] = cb[14] > 0 ? 1.0f : 0.0f;
    cb[12] = gun ? 1.0f : 0.0f;
    cb[13] = s_lw_k[0] * wpn_water_bend_scale();
    srvs[0] = scv;
    srvs[1] = scr ? s_lw_srv : NULL;
    srvs[2] = gun ? s_ww_srv : NULL;
    srvs[3] = gun ? z->srv : NULL;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_lw_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);                          /* the depth plane may still be bound as the depth target: a bound target nulls its texture view */
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_lw_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_lw_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_lw_cb);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_lw_smp);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 4, srvs);
    if (cb[15] > 0) {
        D3D11_VIEWPORT down_vp = { 0, 0, 256, 144, 0, 1 };
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &down_vp);
        ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_off, NULL, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_lw_down, NULL);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
        ID3D11DeviceContext_GenerateMips(s_ctx, s_lw_soft);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 4, 1, &s_lw_soft);
        cb[15] = 0;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_lw_cb, 0, NULL, cb, 0, 0);
    }
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
    vp.TopLeftX = 0; vp.TopLeftY = 0; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    vp.Width = (float)W; vp.Height = (float)H;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_ao_bs_off ? s_ao_bs_off : NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 4, nosrv);
    if (cb[14] > 0) ID3D11DeviceContext_PSSetShaderResources(s_ctx, 4, 1, nosrv);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    bind_forget();
    s->dirty = 1;
    s_lw_done = s_frame;
    s_lw_ran++;
}

void nv2a_gpu_filter_pass(void) { int gp_ = gp_push(GP_LENSWATER); lens_run(1); gp_set(GP_FILTER); filter_run(); gp_set(gp_); }

/* The executor reached the weapon pass's begin marker: the world is drawn. */
void nv2a_gpu_ao_pass(void)
{
    if (AO_ON)
        { int gp_ = gp_push(GP_AO); ao_run(0); gp_set(gp_); }
}

/* [AO] every 5 s while the setting is on, from nv2a_gpu_frame: also when no frame got AO (that is when the line matters most). */
static void ao_log(void)
{
    static time_t last;
    static uint32_t frames;
    time_t now = time(NULL);
    uint32_t skipped = s_ao_skip[1] + s_ao_skip[2] + s_ao_skip[3] + s_ao_skip[4] + s_ao_skip[5];
    static uint32_t ring[2][24];
    static unsigned ri;
    ring[0][ri % 24u] = s_sky_trig;          /* [SKYFRAMES]: per frame, the world draws made before the sky pass and the scene-target draws made after it */
    ring[1][ri % 24u] = s_aod_after;
    ri++;
    s_sky_trig = 0;
    s_aod_after = 0;
    frames++;
    if (now - last < 5)
        return;
    if (last && g_gpu_sky > 0) {
        char ln[400];
        int o = 0, i;
        for (i = 0; i < 24; i++)
            o += snprintf(ln + o, sizeof ln - (size_t)o, " %u/%u", ring[0][(ri + (unsigned)i) % 24u], ring[1][(ri + (unsigned)i) % 24u]);
        fprintf(stderr, "[SKYFRAMES] last 24 frames, before/after the sky pass:%s\n", ln);
    }
    if (last)
        fprintf(stderr, "[AO] level %d: %u frames, AO ran %u (weapon marker %u, hud draw or depth clear %u); no AO because: no projection %u, no world view %u, few draws %u, no depth/target %u, init failed %u; "
                        "no trigger at all %d | A %.6f B %.6f tan %.3f %.3f half %ux%u\n",
                g_gpu_ao, frames, s_ao_ran, s_ao_by[0], s_ao_by[1], s_ao_skip[1], s_ao_skip[2], s_ao_skip[3], s_ao_skip[4], s_ao_skip[5],
                (int)frames - (int)s_ao_ran - (int)skipped, (double)s_ao_A, (double)s_ao_B, (double)s_plx_tan_h, (double)s_plx_tan_v, s_ao_w2, s_ao_h2);
    if (last)
        fprintf(stderr, "[AODIAG] in 5 s: draws %u, big landscape target %u, with depth %u, depth write %u, not weapon pass %u, not weapon/HUD draw %u | widest target %ux%u | sky %d state %d: pass ran %u of %u frames that reached it (trigger: weapon marker %u, HUD draw %u, depth clear %u, early before the first particle %u), %u frames in all\n",
                s_aod[0], s_aod[1], s_aod[2], s_aod[3], s_aod[4], s_aod[5], s_aod_w, s_aod_h, g_gpu_sky, s_sky_state, s_sky_ran, s_sky_try, s_sky_why[0], s_sky_why[1], s_sky_why[2], s_sky_why[3], frames);
    memset(s_aod, 0, sizeof s_aod);
    s_sky_ran = s_sky_try = 0;
    memset(s_sky_why, 0, sizeof s_sky_why);
    if (last && g_gpu_spec > 0)
        fprintf(stderr, "[GLOSS] %d map(s): draws %u, world-marked %u, on the scene target %u, specialised shaders on %u | %u wrote the gloss target in 5 s, %u waited for their shader to compile\n",
                (s_pbr_n > 0 ? s_pbr_n : 0), s_gl_why[0], s_gl_why[1], s_gl_why[2], s_gl_why[3], s_gl_draws, s_gl_pend);
    s_gl_draws = s_gl_pend = 0;
    memset(s_gl_why, 0, sizeof s_gl_why);
    last = now;
    frames = 0;
    s_ao_ran = 0;
    memset(s_ao_by, 0, sizeof s_ao_by);
    memset(s_ao_skip, 0, sizeof s_ao_skip);
}

/* A batch: nverts vertices, drawn as a triangle list -- in order, or
 * through idx (nidx indices into v) when the executor sends each vertex
 * once (nv2a_gpu_draw_indexed). */
static float wpn_amount(int kind);
static void wpn_bind(const GpuSurf *s, const Nv2aGpuProgram *pg);
static void wpn_bind_chrain(void);
static int s_wpn_hand_draw;                    /* the draw being bound is the hands / arms: no weapon light, no reflection */
/* The bloom glow's draw: the last picture of the game's blur chain (a 64x64 target) added over the whole scene, blend
 * src alpha / one. */
static int bloom_draw(const Nv2aGpuState *st, const GpuSurf *s)
{
    const Nv2aGpuTexture *bt = &st->tex[0];
    /* St. Nazaire levels: 64x64 glow, src alpha / one. Other levels (Russia, Africa, Bulge) still showed the glow, so any small
     * render-target picture added (dst one) over a big target counts: 128/256 glow pictures, src one or src alpha. */
    return bt->valid && bt->from_surface && bt->surf_w <= 256 && bt->surf_h <= 256
           && s->d.width >= 512 && st->rs.blend_enable
           && (st->rs.blend_src == 0x302 || st->rs.blend_src == 1) && st->rs.blend_dst == 1;
}
/* [BLOOMDIAG]: every different (glow size, blend, target) combination of small render-target pictures drawn over a big target, once. */
static void bloom_diag(const Nv2aGpuState *st, const GpuSurf *s)
{
    static uint64_t seen[24];
    static int n;
    const Nv2aGpuTexture *bt = &st->tex[0];
    uint64_t k;
    int i;
    if (!bt->valid || !bt->from_surface || bt->surf_w > 256 || bt->surf_h > 256 || s->d.width < 512 || !st->rs.blend_enable)
        return;
    k = ((uint64_t)bt->surf_w << 48) | ((uint64_t)bt->surf_h << 32) | ((uint64_t)(st->rs.blend_src & 0xFFFF) << 16) | (uint64_t)(st->rs.blend_dst & 0xFFFF);
    for (i = 0; i < n; i++)
        if (seen[i] == k)
            return;
    if (n >= 24)
        return;
    seen[n++] = k;
    fprintf(stderr, "[BLOOMDIAG] glow picture %ux%u over target %ux%u, blend src %04x dst %04x -> %s\n", (unsigned)bt->surf_w, (unsigned)bt->surf_h,
            (unsigned)s->d.width, (unsigned)s->d.height, (unsigned)st->rs.blend_src, (unsigned)st->rs.blend_dst,
            (g_gpu_bloom <= 0 && bloom_draw(st, s)) ? "skipped (bloom off)" : "kept");
}
int g_dbg_dret;                              /* why the last draw_common did not draw (0: it reached the draw call, 1..10: early return sites) */
static void draw_common(const Nv2aGpuState *st, const Nv2aGpuVertex *v,
                        uint32_t nverts, const uint32_t *idx, uint32_t nidx,
                        const Nv2aGpuProgram *pg)
{
    static PSConsts pc;
    GpuSurf *s;
    GpuDepth *z;
    UINT bytes = nverts * (UINT)sizeof(Nv2aGpuVertex), stride = sizeof(Nv2aGpuVertex);
    UINT first;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11VertexShader *vs_own = NULL;
    uint32_t c_lo, c_hi;
    int i, fold_base = 0, geo_v = 0, geo_i = 0;      /* geo_*: the vertices / triangles are the card's own copy */
    uint32_t vbase = 0;

    g_dbg_dret = 0;
    if (s_prof_on < 0)
        s_prof_on = getenv("RECOMP_GPU_PROF") != NULL;
    if (s_prof_on > 0) {
        s_prof_t = __rdtsc();
        s_prof_draws++;
    }

    if (pg)
        bytes = nverts * pg->nused * 16u;
    if (s_on <= 0 || !nverts || bytes > (pg ? GPU_VIN_BYTES : s_vb_bytes))
        { g_dbg_dret = 1; return; }
    /* Viewport transform before rasterization. The guest still updates both
     * players, but only the local world, weapon and HUD reach the GPU. */
    int camera = 0;
    LONG local = g_netplay_view;
    int overlay=0, optical=0;
    /* Skip the final full-frame split dividers. */
    if (local && st->clip_w==640 && st->clip_h==480 && nverts>=2 && nverts<=6 &&
        (!pg || pg->slot[0]<pg->nused)) {
        float left=640,right=0,top=480,bottom=0;
        for (unsigned i=0;i<nverts;i++) {
            const float *pos=pg ? pg->vin[i*pg->nused+pg->slot[0]] : v[i].pos;
            if (pos[0]<left) left=pos[0];
            if (pos[0]>right) right=pos[0];
            if (pos[1]<top) top=pos[1];
            if (pos[1]>bottom) bottom=pos[1];
        }
        if (local>=5 && bottom-top>=475 && left>=318 && right<=322) return;
        if (right-left>=635 && top>=238 && bottom<=242) return;
        /* Blood and flash tints can be drawn in absolute player coordinates
         * after the scissor has already been restored to the whole display. */
        if (bottom-top>=238 && bottom-top<=240) {
            overlay=pg ? online_rect(local,pg->vin,nverts,pg->nused,pg->slot[0],0)
                       : online_rect(local,(const float (*)[4])v,nverts,sizeof(*v)/16,0,0);
            if (overlay && overlay!=local) return;
        }
    }
    Nv2aGpuState expanded;
    if (local && st->clip_w>=318 && st->clip_w<=322 && st->clip_h>=236 && st->clip_h<=242) {
        camera=5+(st->clip_x>160)+2*(st->clip_y>120);
        if (g_online_return || camera!=local) return;
        expanded=*st;
        expanded.color.width=640;
        expanded.color.height=480;
        st=&expanded;
    } else if (local && st->clip_w==640 && st->clip_h>=236 && st->clip_h<=242) {
        camera = st->clip_y>120 ? 2 : 1;
        if (g_online_return || camera != local) return;
        if (st->color.height<480) {
            expanded=*st;
            expanded.color.height=480;
            st=&expanded;
        }
    }
    /* Keep damage and death feedback. A screen copy now samples the
     * expanded scene rather than replaying half of the framebuffer. */
    int screen_copy=local && (nverts==4 || nverts==6) &&
        st->tex[0].from_surface && st->tex[0].surf_w==640 && st->tex[0].surf_h==480 &&
        (camera || overlay || (st->clip_w==256 && st->clip_h==256));
    s = surf_get(&st->color);
    if (!s)
        { g_dbg_dret = 2; return; }
    bloom_diag(st, s);
    if (g_gpu_bloom <= 0 && bloom_draw(st, s))
        { g_dbg_dret = 3; return; }
    if (s_wr_mapped && g_gpu_cs && pg && !g_nv_wpn_pass && pg->nins==34 && pg->nused==5 && !pg->weapon && st->rs.depth_write)
        wr_track_root(pg);
    if (pg && pg->weapon && (s_wpn_level > 0 || ground_snow_on()))
        { int gp_ = gp_push(GP_GUNENV); wpn_before_draw(s); gp_set(gp_); }
    if (AO_ON && s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12) {   /* the main scene's target: landscape, not a square shadow map or a small reflection */
        /* AMBIENT OCCLUSION: remember the world's target and depth; the first HUD draw of a frame with no weapon pass runs it (the
         * weapon pass's begin marker is the normal trigger, nv2a_gpu_ao_pass) */
        if (pg && pg->hud_k > 0.0f && s_ao_draws && s_ao_done != s_frame) {
            { int gp_ = gp_push(GP_AO); ao_run(1); gp_set(gp_); }
        }
        if (pg && pg->hud_k > 0.0f && s_ao_draws && ((g_gpu_filter > 0 && s_sf_done != s_frame) || lens_water_active())) {   /* no weapon pass end marker this frame: the lens drops and the filter run before the first HUD draw */
            { int gp_ = gp_push(GP_LENSWATER); lens_run(0); gp_set(GP_FILTER); filter_run(); gp_set(gp_); }
        }
        /* SKY: smoke, fire and tracers are drawn without writing depth, so a sky pass run late (after them) takes their pixels for sky and
         * paints the clouds over them. Run it before the frame's FIRST such draw instead: after the solid world (20 or more draws that wrote
         * depth), before the first blended draw that does not. Once per frame; if it cannot run then, the normal trigger still paints it. */
        if ((g_gpu_sky > 0 || PL_ON) && s_sky_done != s_frame && s_sky_tried != s_frame && s_ao_draws >= 20u && s == s_ao_s
            && st->rs.blend_enable && !st->rs.depth_write && !g_nv_wpn_pass && !(pg && (pg->weapon || pg->hud_k > 0.0f))) {
            s_sky_tried = s_frame;
            { int gp_ = gp_push(GP_SKY); ao_run(3); gp_set(gp_); }
        }
    }
    z = depth_get(st->zeta_va, s->d.width, s->d.height);
    if (AO_ON) {   /* [AODIAG]: which condition the world draws fail (logged with the [AO] line) */
        s_aod[0]++;
        if (s->d.width > s_aod_w) { s_aod_w = s->d.width; s_aod_h = s->d.height; }
        if (s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12) {
            s_aod[1]++;
            if (s_ao_done == s_frame) s_aod_after++;
            if (z) s_aod[2]++;
            if (st->rs.depth_write) s_aod[3]++;
            if (!g_nv_wpn_pass) s_aod[4]++;
            if (!(pg && (pg->weapon || pg->hud_k > 0.0f))) s_aod[5]++;
        }
    }
    if (AO_ON && z && s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12 && st->rs.depth_write && !g_nv_wpn_pass && !(pg && (pg->weapon || pg->hud_k > 0.0f))) {
        s_ao_s = s;
        s_ao_z = z;
        s_ao_key_tex = s->tex;
        s_ao_draws++;
    }
    /* GIBS IN THE STREAM: the border between the solid draws (20 or more wrote depth) and the first one that blends without writing it (smoke, fire,
     * particles, far faded walls and crates, glass). The sky run above went first; the chunks follow, into the live depth, so everything the game draws
     * from here on tests against them (nv2a_gib.inc). Once per frame; if it cannot, the depth clear draws them as before. */
    if (pg && z && s == s_ao_s && z == s_ao_z && st->rs.depth_write && !g_nv_wpn_pass && s_gib_in != s_frame && !pg->weapon && pg->hud_k <= 0.0f
        && ((pg->nins == 23 && pg->nused == 3) || (pg->nins == 25 && pg->nused == 4)) && gib_any())
        gib_snap(st, pg, s);                                /* the static world's draws: their transform is the camera's, exactly as the GPU gets it */
    /* THE WEAPON CRATE goes in at the same border, before the gibs (their depth copy then holds it as part of the world) */
    if (game_crate_active() && z && s == s_ao_s && z == s_ao_z && s_ao_draws >= 20u && s_world_over != s_frame
        && st->rs.blend_enable && !st->rs.depth_write && !g_nv_wpn_pass && !(pg && (pg->weapon || pg->hud_k > 0.0f))
        && s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12)
        { int gp_ = gp_push(GP_CRATE); crate_world_draw(s, z, 1); gp_set(gp_); }
    if (z && gib_any() && s == s_ao_s && z == s_ao_z && s_ao_draws >= 20u && s_ao_done != s_frame && s_gib_in != s_frame
        && st->rs.blend_enable && !st->rs.depth_write && !g_nv_wpn_pass && !(pg && (pg->weapon || pg->hud_k > 0.0f))
        && s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12)
        { int gp_ = gp_push(GP_GIBS); gib_inline(s, z); gp_set(gp_); }
    if (game_blood_fx_get() && z && s->d.width >= 600 && s->d.height >= 400) {
        if (s_pd_mid && !s_pd_late_ok && !st->rs.depth_write && st->rs.depth_test_enable && nverts > 8u && st->rs.depth_func != 0x202)
            s_fl_dg[0]++;
        else if (s_pd_late_ok && pg)
            s_fl_dg[1]++;
    }
    if (nv2a_gpu_pd_on() && z && s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12 && st->rs.depth_write && !g_nv_wpn_pass && !(pg && (pg->weapon || pg->hud_k > 0.0f))) {
        s_pd_z = z;
        if(!s_pd_mid) fx_scene=s;
        if (s_pd_mid) s_pd_post++; else s_pd_draws++;
    }
    set_target(s, z, camera);
    {
        D3D11_RECT r;
        r.left = camera>=5 ? 0 : SC_X(st->clip_x);
        r.top = camera ? 0 : SC_Y(st->clip_y);
        r.right = camera>=5 ? SC_W(s->d.width) : SC_X(st->clip_x + st->clip_w);
        r.bottom = camera ? SC_H(s->d.height) : SC_Y(st->clip_y + st->clip_h);
        if (!s_bind.sc || memcmp(&r, &s_bind.rect, sizeof r)) {
            ID3D11DeviceContext_RSSetScissorRects(s_ctx, 1, &r);
            s_bind.sc = 1;
            s_bind.rect = r;
        }
    }

    PROF_MARK(0);
    if (pg) {
        /* The program, the constants and the vertices' inputs. */
        VDrawConsts dc;
        static VDrawConsts last_dc;
        static int last_dc_ok;
        /* The inputs' start: D3D's SV_VertexID leaves out the base vertex,
         * so a base vertex cannot carry it. An indexed draw puts its inputs
         * at a whole vertex and adds that vertex to its indices, which
         * leaves the per-draw constants the same from draw to draw (a
         * DISCARD map each draw was a good part of the driver's time);
         * a non-indexed one (and the stream-out check) passes the start in
         * the constants. */
        UINT unit = pg->nused * 16u;
        if (s_geo && idx && !s_cap_out && pg->vin == s_geo->vin && nverts == s_geo->nv && pg->nused == s_geo->nused && geo_place(s_geo)) {
            geo_v = 1;
            geo_i = idx == s_geo->gi && nidx == s_geo->ngi;
            fold_base = 1;
            vbase = s_geo->vbase;
        }
        if (!geo_v) {
        if (idx && unit && !s_cap_out) {
            s_vin_pos = (s_vin_pos + unit - 1u) / unit * unit;
            fold_base = 1;
        }
        if (s_vin_pos + bytes > GPU_VIN_BYTES)
            s_vin_pos = 0;
        if (fold_base)
            vbase = s_vin_pos / unit;
        if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_vin, 0,
                                           s_vin_pos ? D3D11_MAP_WRITE_NO_OVERWRITE
                                                     : D3D11_MAP_WRITE_DISCARD, 0, &m)))
            { g_dbg_dret = 4; return; }
        uint8_t *upload = (uint8_t *)m.pData + s_vin_pos;
        memcpy(upload, pg->vin, bytes);
        if (camera && nverts==4 && pg->nins==9 && pg->nused==3 &&
            pg->slot[0]==0 && !st->tex[0].from_surface)
            optical=online_scope_quad(pg->vin,(float (*)[4])upload,st->clip_w,st->clip_h,
                                       recomp_present_aspect(16.f/9.f));
        if (overlay)
            expand_online_rect(local,pg->vin,(float (*)[4])upload,nverts,pg->nused,pg->slot[0],0);
        if (screen_copy) {
            for (unsigned j=0;j<pg->nused;j++) {
                if (j==pg->slot[0]) continue;
                expand_online_rect(local,pg->vin,(float (*)[4])upload,nverts,pg->nused,j,st->tex[0].normalized);
            }
        }
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_vin, 0);
        }
        PROF_MARK(1);
        first = 0;
        if (pg->prog_version != s_vsp_ver || pg->nins != s_vsp_nins || (const void *)pg->prog != s_vsp_ptr) {
            s_vsp_cur = s_cap_out ? NULL : vsp_find(pg->prog, pg->nins);
            s_vsp_ver = pg->prog_version;
            s_vsp_nins = pg->nins;
            s_vsp_ptr = pg->prog;
        }
        vs_own = NULL;
        if (s_vsp_cur && s_vsp_cur->state == 2 && !s_cap_out) {
            if (!s_vsp_cur->seen)
                s_vsp_cur->seen = s_frame;
            if (s_vsp_cur->seen != s_frame)
                vs_own = s_vsp_cur->vs;
        }
        if (!vs_own && (pg->prog_version != s_prog_loaded_ver || pg->nins != s_prog_loaded_n
            || (const void *)pg->prog != s_prog_loaded_ptr)) {
            if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_cb_prog, 0,
                                               D3D11_MAP_WRITE_DISCARD, 0, &m)))
                { g_dbg_dret = 5; return; }
            memcpy(m.pData, pg->prog, (size_t)(pg->nins > 136 ? 136 : pg->nins) * 16);
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_cb_prog, 0);
            s_prog_loaded_ver = pg->prog_version;
            s_prog_loaded_n = pg->nins;
            s_prog_loaded_ptr = pg->prog;
        }
        c_lo = s_vsp_cur ? s_vsp_cur->clo : 0;
        c_hi = s_vsp_cur ? s_vsp_cur->chi : 192;
        if (pg->const_version != s_const_loaded_ver || c_lo < s_const_loaded_lo || c_hi > s_const_loaded_hi) {
            if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_cb_const, 0,
                                               D3D11_MAP_WRITE_DISCARD, 0, &m)))
                { g_dbg_dret = 6; return; }
            memcpy((uint8_t *)m.pData + c_lo * 16, pg->consts + c_lo, (size_t)(c_hi - c_lo) * 16);
            s_const_loaded_lo = c_lo;
            s_const_loaded_hi = c_hi;
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_cb_const, 0);
            s_const_loaded_ver = pg->const_version;
        }
        memset(&dc, 0, sizeof dc);
        dc.di[0] = pg->nins > 136 ? 136 : pg->nins;
        dc.di[1] = pg->nused;
        dc.di[2] = fold_base ? 0u : s_vin_pos / 16u;
        {
            static int noclip = -1;
            if (noclip < 0)
                noclip = getenv("RECOMP_GPU_VS_NOCLIP") != NULL;
            dc.di[3] = (uint32_t)pg->near_z | (noclip ? 2u : 0u);
        }
        dc.df[0] = pg->aa_sx;
        dc.df[1] = pg->aa_sy;
        dc.df[2] = pg->near_o2;
        dc.df[3] = optical ? 0.f : pg->hud_k;
        dc.hud[0] = pg->hud_shift;
        if (dc.df[3] < 0) {
            dc.hud[1] = pg->hud_anchor_x;
            dc.hud[2] = camera>=5 ? 1.f : 0.f;
            dc.hud[3] = pg->scope_mask ? 1.f : 0.f;
        } else {
            dc.hud[1] = pg->hud_ys;
            dc.hud[2] = pg->hud_yo;
            dc.hud[3] = 0;
        }
        dc.fogp[0] = pg->fog_param[0];
        dc.fogp[1] = pg->fog_param[1];
        dc.fogp[2] = (pg->fog_enable && g_gpu_rtest != 3) ? 1.0f : 0.0f;
        memcpy(&dc.fogp[3], &pg->fog_mode, 4);
        memcpy(dc.slot, pg->slot, sizeof dc.slot);
        if (!last_dc_ok || memcmp(&dc, &last_dc, sizeof dc)) {
            if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_cb_draw, 0,
                                               D3D11_MAP_WRITE_DISCARD, 0, &m)))
                { g_dbg_dret = 7; return; }
            memcpy(m.pData, &dc, sizeof dc);
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_cb_draw, 0);
            last_dc = dc;
            last_dc_ok = 1;
        }
        if (!geo_v)
            s_vin_pos += bytes;
    } else {
        /* Vertices: a ring, rewound (DISCARD) when it fills. */
        if (s_vb_pos + bytes > s_vb_bytes)
            s_vb_pos = 0;
        if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_vb, 0,
                                           s_vb_pos ? D3D11_MAP_WRITE_NO_OVERWRITE
                                                    : D3D11_MAP_WRITE_DISCARD, 0, &m)))
            { g_dbg_dret = 8; return; }
        uint8_t *upload=(uint8_t *)m.pData+s_vb_pos;
        memcpy(upload,v,bytes);
        if (overlay)
            expand_online_rect(local,(const float (*)[4])v,(float (*)[4])upload,nverts,sizeof(*v)/16,0,0);
        if (screen_copy)
            expand_online_rect(local,(const float (*)[4])v,(float (*)[4])upload,nverts,sizeof(*v)/16,
                               offsetof(Nv2aGpuVertex,tex)/16,st->tex[0].normalized);
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_vb, 0);
        first = s_vb_pos / stride;
        s_vb_pos += bytes;
    }
    PROF_MARK(2);
    if (idx && !geo_i) {
        UINT ibytes = nidx * 4u;
        if (!nidx || ibytes > GPU_IB_BYTES || !s_ib)
            { g_dbg_dret = 9; return; }
        if (s_ib_pos + ibytes > GPU_IB_BYTES)
            s_ib_pos = 0;
        if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_ib, 0,
                                           s_ib_pos ? D3D11_MAP_WRITE_NO_OVERWRITE
                                                    : D3D11_MAP_WRITE_DISCARD, 0, &m)))
            { g_dbg_dret = 10; return; }
        if (vbase) {
            uint32_t *d = (uint32_t *)((uint8_t *)m.pData + s_ib_pos), k;
            for (k = 0; k < nidx; k++)
                d[k] = idx[k] + vbase;
        } else
            memcpy((uint8_t *)m.pData + s_ib_pos, idx, ibytes);
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_ib, 0);
    }

    PROF_MARK(3);
    /* Constants. */
    {
        VSConsts vc;
        vc.v[0] = 1.0f / (float)s->d.width;
        vc.v[1] = 1.0f / (float)s->d.height;
        vc.v[2] = 1.0f / (st->zscale > 0 ? st->zscale : 16777215.0f);
        vc.v[3] = 0;
        {
            static VSConsts last;
            if ((!s_vc_ok || memcmp(&vc, &last, sizeof vc))
                && SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_cb_vs, 0,
                                                     D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                memcpy(m.pData, &vc, sizeof vc);
                ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_cb_vs, 0);
                last = vc;
                s_vc_ok = 1;
            }
        }
    }
    PROF_MARK(4);
    /* The combiner's part of the constants depends on the program alone, and
     * the program is the same for most draws: keep it (st->prog_ver). */
    static PSConsts pc_rc;
    static uint32_t pc_rc_ver;
    int pc_hit = st->prog_ver && st->use_rc && st->prog && pc_rc_ver == st->prog_ver;
    if (pc_hit)
        memcpy(&pc, &pc_rc, sizeof pc);
    else
        memset(&pc, 0, sizeof pc);
    if (!pc_hit && st->use_rc && st->prog) {
        const Nv2aRcProg *p = st->prog;
        uint32_t k;
        pc.misc[0] = (int32_t)p->n;
        pc.misc[1] = (int32_t)p->mux_msb;
        pc.misc[2] = (int32_t)p->stage0_on;
        pc.misc[3] = (int32_t)p->has_final;
        pc.misc2[0] = (int32_t)p->fflags;
        memcpy(pc.fc0, p->fc0, 16);
        memcpy(pc.fc1, p->fc1, 16);
        for (k = 0; k < p->n && k < 8; k++) {
            const Nv2aRcStage *g = &p->st[k];
            memcpy(pc.c0[k], g->c0, 16);
            memcpy(pc.c1[k], g->c1, 16);
            pc.fl[k][0] = (int32_t)g->fl;
            pc.fl[k][1] = (int32_t)g->afl;
            pc.fl[k][2] = g->dst_ab | (g->dst_cd << 4) | (g->dst_sum << 8);
            pc.fl[k][3] = g->adst_ab | (g->adst_cd << 4) | (g->adst_sum << 8);
            pc.outm[k][0] = g->pre;
            pc.outm[k][1] = g->mul;
            pc.outm[k][2] = g->apre;
            pc.outm[k][3] = g->amul;
            fill_in(&pc, k * 8 + 0, &g->A);
            fill_in(&pc, k * 8 + 1, &g->B);
            fill_in(&pc, k * 8 + 2, &g->C);
            fill_in(&pc, k * 8 + 3, &g->D);
            fill_in(&pc, k * 8 + 4, &g->aA);
            fill_in(&pc, k * 8 + 5, &g->aB);
            fill_in(&pc, k * 8 + 6, &g->aC);
            fill_in(&pc, k * 8 + 7, &g->aD);
        }
        fill_in(&pc, 64, &p->E);
        fill_in(&pc, 65, &p->F);
        fill_in(&pc, 66, &p->A);
        fill_in(&pc, 67, &p->B);
        fill_in(&pc, 68, &p->C);
        fill_in(&pc, 69, &p->D);
        fill_in(&pc, 70, &p->G);
        pc.misc2[1] = 1;
        if (st->prog_ver) {
            pc_rc = pc;
            pc_rc_ver = st->prog_ver;
        }
    }
    pc.misc2[2] = (int32_t)(st->alpha_test != 0 && g_gpu_rtest != 2);
    pc.misc2[3] = (int32_t)st->alpha_func;
    pc.misc3[0] = (int32_t)st->alpha_ref;
    /* A small see-through quad (icon, squad marker, flame, glow): it gets the no-shade mark (below), and a pixel that adds nothing to the
     * picture must not get it, or AO / contact shadows / shine vanish in the whole rectangle round the picture. Discarding it changes no colour. */
    if (!pc.misc2[2] && AO_ON && nverts <= 8u && st->rs.blend_enable && !st->rs.depth_write && st->rs.depth_test_enable && !st->rs.stencil_enable) {
        int src = st->rs.blend_src, dst = st->rs.blend_dst, fn = 0;
        if (src == 0x302 && dst == 0x303) fn = 0x204;               /* alpha blend: alpha above 0 */
        else if (src == 0x302 && dst == 1) fn = 0x20A;              /* additive by alpha */
        else if (src == 1 && dst == 1) fn = 0x209;                  /* additive: black adds nothing */
        if (fn) {
            pc.misc2[2] = 1;
            pc.misc2[3] = fn;
            pc.misc3[0] = 0;
        }
    }
    pc.misc3[1] = (int32_t)st->clip_plane_mode;
    pc.misc3[2] = (int32_t)st->stage_program;
    pc.misc3[3] = st->textured;
    memcpy(pc.fogc, st->fog_color, 16);
    pc.wpn[0] = (pg && pg->weapon && nv2a_gpu_weapon_active()) ? 1.0f : (pg && pg->chrain && nv2a_gpu_chrain_on()) ? 2.0f : 0.0f;   /* only a flag: the shader variant (the light's strength is in the WPN cbuffer); 2 = the lean rain one on a soldier */
    extern volatile int g_trial_port_lighting;
    if (g_trial_port_lighting && pg && (pc.wpn[0]>0 ||
        (pg->hud_k<=0 && st->rs.depth_test_enable &&
         ((pg->nins==34 && pg->nused==5) || pg->weapon || g_nv_wpn_pass)))) {
        /* Negative selects colour correction alone, including secondary lighting passes. */
        pc.wpn[0]=pc.wpn[0]>0 ? pc.wpn[0]+.25f : -1.f;
        static unsigned seen;
        unsigned bit=(g_nv_wpn_pass || pg->weapon ? 1u : 2u) << (pc.wpn[0]<0 ? 2 : 0);
        if (!(seen & bit)) {
            seen |= bit;
            fprintf(stderr,"[PORTCOLOR] 1_4 pass %u, variant %.2f\n",bit,pc.wpn[0]);
        }
    }
    /* Parallax: the executor marked this draw as an opaque world one (plx_batch); the level and the view are read here. */
    ID3D11ShaderResourceView *plx_srv = NULL;          /* the height map to bind at t5 */
    PbrEnt *pe = (pg && pg->parallax && !pc.wpn[0]) ? pbr_get(pg->plx_hash, pg->plx_phash) : NULL;   /* the material maps of this texture (<hash>_h/_n/_r/_e/_m in mods\textures), if any */
    if (pg && pg->parallax && !pc.wpn[0]) {
        int lv = nv2a_gpu_parallax_level();
        ID3D11ShaderResourceView *hm = (lv > 0 && pe) ? pe->h : NULL;
        static int guess = -1;
        if (guess < 0) { const char *e = getenv("RECOMP_PARALLAX_GUESS"); guess = e && *e == '1'; }   /* 1: textures with no height map get the brightness guess (it looked poor) */
        if (lv > 0 && s_pss_on != 0 && (hm || guess)) {
            static float depth_m = -1.0f, hdepth_m, fade_m, lim_f;
            if (depth_m < 0.0f) {
                const char *e = getenv("RECOMP_PARALLAX_DEPTH"), *f = getenv("RECOMP_PARALLAX_FADE"), *g = getenv("RECOMP_PARALLAX_HDEPTH"), *l = getenv("RECOMP_PARALLAX_LIM");
                lim_f = l ? (float)atof(l) : 0.06f;         /* the largest shift, as a fraction of the texture */
                if (!(lim_f > 0.0f && lim_f <= 0.5f)) lim_f = 0.06f;
                depth_m = e ? (float)atof(e) : 0.012f;      /* the guess: how deep the deepest texel sits, metres (a brick's mortar groove is about 1 cm) */
                hdepth_m = g ? (float)atof(g) : 0.06f;      /* with a height map (clean, so it can be deeper) */
                fade_m = f ? (float)atof(f) : 14.0f;        /* gone beyond this distance (it fades over the last 40 %) */
                if (!(depth_m > 0.0f && depth_m < 1.0f)) depth_m = 0.012f;
                if (!(hdepth_m > 0.0f && hdepth_m < 1.0f)) hdepth_m = 0.06f;
                if (!(fade_m > 1.0f && fade_m < 500.0f)) fade_m = 14.0f;
            }
            if (hm) {
                pc.plx2[0] = 1.0f;
                plx_srv = hm;
            }
            pc.plx0[0] = s_plx_tan_h;
            pc.plx0[1] = s_plx_tan_v;
            pc.plx0[2] = (float)SC_W(s->d.width);       /* the real target's size (see the dynamic lights above) */
            pc.plx0[3] = (float)SC_H(s->d.height);
            pc.plx2[1] = lim_f;
            pc.plx1[0] = hm ? hdepth_m : depth_m;
            pc.plx1[1] = (float)lv;
            pc.plx1[2] = fade_m;
            {   static int dbg = -1;
                if (dbg < 0) { const char *e = getenv("RECOMP_PARALLAX_DEBUG"); dbg = e && *e == '1'; }
                pc.plx1[3] = dbg ? 1.0f : 0.0f;
            }
            s_plx_sent++;
        }
    }
    /* Surface shine maps: this opaque world draw's texture has a rough or metallic map (<hash>_r / _m.png) -> its shader writes the shine (gloss) target too */
    ID3D11ShaderResourceView *gl_srv = NULL;
    if (g_gpu_spec > 0) {                                    /* [GLOSS] counters: where the chain stops */
        s_gl_why[0]++;
        if (pg && pg->parallax) s_gl_why[1]++;
        if (pg && pg->parallax && s == s_ao_s) s_gl_why[2]++;
        if (pg && pg->parallax && s == s_ao_s && s_pss_on != 0) s_gl_why[3]++;
    }
    if (g_gpu_spec > 0 && pg && pg->parallax && !pc.wpn[0] && s_pss_on != 0 && s == s_ao_s && !g_nv_wpn_pass) {
        gl_srv = pe ? pe->m : NULL;                          /* gloss / rough / metallic, packed (red = gloss, green = metallic) */
        if (gl_srv && gloss_target(SC_W(s->d.width), SC_H(s->d.height)))
            pc.plx2[2] = 1.0f;
        else
            gl_srv = NULL;
    }
    /* Emissive and normal maps: forward effects in the draw's own shader, they need neither the shine nor the parallax setting. The normal map
     * shades the baked colour by the sun's N.L with the map's normal against the surface's (the frame comes from the screen derivatives:
     * the game's meshes carry no tangents), so it needs the view's field of view (the same constants as the parallax). */
    ID3D11ShaderResourceView *pbr_n = NULL, *pbr_e = NULL, *tree_d = NULL;
    if (pe && !pc.wpn[0] && s_pss_on != 0 && !g_nv_wpn_pass && (pe->e || pe->n)) {
        int fl = 0;
        static float strength = -1.0f;                   /* RECOMP_PBR_NORMAL: how far the map tilts the normal (default 2), RECOMP_PBR_DEBUG=1: negative = debug colours */
        if (strength == -1.0f) {
            const char *sv = getenv("RECOMP_PBR_NORMAL"), *dv = getenv("RECOMP_PBR_DEBUG");
            strength = sv ? (float)atof(sv) : 2.0f;
            if (!(strength > 0.0f && strength < 10.0f)) strength = 2.0f;
            if (dv && *dv == '1') strength = -strength;
        }
        if (pe->e) { fl |= 1; pbr_e = pe->e; pc.pbr[3] = strength; }
        if (pe->n && s_plx_tan_h > 0.05f && s_plx_tan_v > 0.05f) {
            fl |= 2; pbr_n = pe->n;
            {   /* TREE PAGE colour; b1c31c is our one tree with no wind (it lies sideways in its picture) */
                extern int texdec_texmod_get(void);
                float tb, tt;
                if ((stalingrad_tree_has_wind(pe->hash) || pe->hash == 0xb1c31cee40b68f8dULL) && texdec_texmod_get() && tree_colour(&tb, &tt)) {
                    fl |= 8;
                    pc.plx1[1] = 0;
                    pc.plx2[0] = tb;
                    pc.plx2[1] = tt;
                }
            }
            if (stalingrad_tree_has_wind(pe->hash) || grass_has_wind(pe->hash)) {
                extern volatile float tree_wind_gain, tree_wind_bias;
                extern int texdec_texmod_get(void);
                int snowy = snow_map && snow_level > 0;
                fl |= 4;
                pc.plx1[0] = (snowy ? tree_wind_gain : 1.f) * tree_sway_factor();
                pc.plx1[2] = (snowy && !tree_wind_random() ? tree_wind_bias : 0.f) * tree_sway_factor();
                {
                    ID3D11ShaderResourceView *vd = NULL, *vn = NULL;
                    if (stalingrad_tree_has_wind(pe->hash) && texdec_texmod_get() && tree_variant(pe->hash, &vd, &vn)) { tree_d = vd; pbr_n = vn; }   /* F9 off: the game's own tree */
                }
                /* Avoid parallax tearing the thin cutout. Use its unused debug slot for phase. */
                pc.plx1[1] = 0;
                pc.plx1[3] = -(float)(fmod((double)GetTickCount64() * tree_wind_speed(), 5200.0) * (6.283185307 / 5200.0));
            }
            pc.plx0[0] = s_plx_tan_h;
            pc.plx0[1] = s_plx_tan_v;
            pc.plx0[2] = (float)SC_W(s->d.width);
            pc.plx0[3] = (float)SC_H(s->d.height);
            pc.pbr[0] = s_cs_view[0]; pc.pbr[1] = s_cs_view[1]; pc.pbr[2] = s_cs_view[2];
            pc.pbr[3] = strength;
        }
        pc.plx2[3] = (float)fl;
    }
    {   /* [PLXGPU] every 5 s while the setting is on: how many marked draws reached the shader stage, and how many of those found their compiled variant */
        static time_t last;
        time_t now;
        if (g_gpu_parallax > 0 && (now = time(NULL)) - last >= 5) {
            if (last)
                fprintf(stderr, "[PLXGPU] level %d marked %u sent %u variant lookups ready %u pending %u (cbuffer tan %.3f %.3f rt %.0f x %.0f)\n",
                        g_gpu_parallax, s_plx_marked, s_plx_sent, s_plx_ready, s_plx_pending, (double)s_plx_tan_h, (double)s_plx_tan_v,
                        (double)pc.plx0[2], (double)pc.plx0[3]);
            s_plx_marked = s_plx_sent = s_plx_ready = s_plx_pending = 0;
            last = now;
        }
        if (pg && pg->parallax)
            s_plx_marked++;
    }
    /* The bloom glow: its strength is g_gpu_bloom (Off never gets here). */
    if (pg && pg->pickup_glint) {
        pc.wpn[3] = -pickup_pulse();
    }
    {
        const Nv2aGpuTexture *bt = &st->tex[0];
        if (bloom_draw(st, s)) {
            static const float gain[4] = { 0.0f, 0.4f, 0.7f, 1.0f };
            int lv = g_gpu_bloom < 0 ? 0 : g_gpu_bloom > 3 ? 3 : g_gpu_bloom;
            pc.wpn[1] = gain[lv];
            pc.wpn[2] = (float)(s_frame % 61u) * 7.31f;
            pc.wpn[3] = 1.0f / (float)bt->surf_w;       /* one texel of the glow picture (also the "this is the bloom draw" flag) */
        }
    }

    PROF_MARK(5);
    /* Textures and samplers, per stage. */
    for (i = 0; i < 4; i++) {
        const Nv2aGpuTexture *t = &st->tex[i];
        ID3D11ShaderResourceView *srv = NULL;
        ID3D11SamplerState *smp;
        D3D11_SAMPLER_DESC sd;
        uint32_t tw = 1, th = 1, levels = 1;
        int lin;
        if (t->valid && t->from_surface) {
            GpuSurf *ss = surf_for_texture(t->surf_va, t->surf_bpp, t->surf_w,
                                           t->surf_h, t->surf_pitch, t->surf_swizzled);
            if (ss) {
                s_st.rtt++;
                if (ss == s) {
                    srv = scratch_copy(ss);
                } else {
                    if (!ss->srv)
                        ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)ss->tex,
                                                              NULL, &ss->srv);
                    srv = ss->srv;
                }
                tw = ss->d.width;
                th = ss->d.height;
            }
        } else if ((srv = tex_get(t)) != NULL) {
            tw = t->lv_w[0];
            th = t->lv_h[0];
            levels = t->levels;
        }
        if (!srv) {
            pc.tscale[i][2] = 0;
            if (!s_bind.srvs || s_bind.srv[i]) {
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, (UINT)i, 1, &srv);
                s_bind.srv[i] = NULL;
            }
            continue;
        }
        pc.tscale[i][0] = t->normalized ? 1.0f : 1.0f / (float)tw;
        pc.tscale[i][1] = t->normalized ? 1.0f : 1.0f / (float)th;
        pc.tscale[i][2] = 1.0f;
        pc.tscale[i][3] = t->force_alpha ? 1.0f : 0.0f;
        memset(&sd, 0, sizeof sd);
        lin = t->mag == 2 || t->min == 2 || t->min == 4 || t->min == 6;
        if (levels > 1 && t->min >= 3 && t->min <= 6)
            sd.Filter = lin ? D3D11_FILTER_MIN_MAG_MIP_LINEAR
                            : D3D11_FILTER_MIN_MAG_MIP_POINT;
        else
            sd.Filter = lin ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT
                            : D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = addr_mode(t->addr_u, t->border_color);
        sd.AddressV = addr_mode(t->addr_v, t->border_color);
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 1;
        {   /* a new anisotropy level: start the sampler cache afresh (it is small; stepping through the
             * levels would otherwise fill it and make every bind create a sampler) */
            static int seen_aniso = 1;
            if (g_gpu_aniso != seen_aniso) {
                int k;
                seen_aniso = g_gpu_aniso;
                for (k = 0; k < s_nsamp; k++)
                    if (s_samp[k].o) {
                        ID3D11SamplerState_Release(s_samp[k].o);
                        s_samp[k].o = NULL;
                    }
                s_nsamp = 0;
                bind_forget();
            }
        }
        if (g_gpu_aniso > 1 && lin) {                 /* anisotropic filtering (the settings screen) */
            sd.Filter = D3D11_FILTER_ANISOTROPIC;
            sd.MaxAnisotropy = (UINT)g_gpu_aniso;
        }
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.BorderColor[0] = (float)((t->border >> 16) & 0xFF) / 255.0f;
        sd.BorderColor[1] = (float)((t->border >> 8) & 0xFF) / 255.0f;
        sd.BorderColor[2] = (float)(t->border & 0xFF) / 255.0f;
        sd.BorderColor[3] = (float)(t->border >> 24) / 255.0f;
        sd.MinLOD = 0;
        sd.MaxLOD = (levels > 1 && g_gpu_rtest != 1) ? (float)(levels - 1) : 0.0f;
        smp = sampler_get(&sd);
        if (i == 0 && tree_d) srv = tree_d;              /* tree tuning: the chosen variant */
        if (!s_bind.srvs || s_bind.srv[i] != srv) {
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, (UINT)i, 1, &srv);
            s_bind.srv[i] = srv;
        }
        if (!s_bind.srvs || s_bind.smp[i] != smp) {
            ID3D11DeviceContext_PSSetSamplers(s_ctx, (UINT)i, 1, &smp);
            s_bind.smp[i] = smp;
        }
    }
    PROF_MARK(6);
    s_bind.srvs = 1;
    if (plx_srv)
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 5, 1, &plx_srv);
    if (pbr_n)
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 7, 1, &pbr_n);
    if (pbr_e)
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 8, 1, &pbr_e);
    if (pc.wpn[0] > 1.5f) {
        wpn_bind_chrain();
    } else if (pc.wpn[0] > 0.0f) {
        s_wpn_hand_draw = pg && pg->hand;
        wpn_bind(s, pg);
    }
    {
        /* The same constants as the draw before (most of a mesh's draws):
         * the same shader, and nothing to upload. The look-up still runs
         * while the bound shader is the generic one, so a specialised one
         * whose compile has finished is taken up. */
        static PSConsts last;
        int same = s_pc_ok && !memcmp(&pc, &last, sizeof pc);
        if (!same || s_bind.ps == s_ps || !s_bind.ps) {
            ID3D11PixelShader *want = pss_lookup(&pc);
            if (pc.plx1[1] > 0.0f) {
                if (want != s_ps) s_plx_ready++; else s_plx_pending++;
            }
            if (s_bind.ps != want) {
                ID3D11DeviceContext_PSSetShader(s_ctx, want, NULL, 0);
                s_bind.ps = want;
            }
        }
        if (!same
            && SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_cb_ps, 0,
                                                 D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            memcpy(m.pData, &pc, sizeof pc);
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_cb_ps, 0);
            last = pc;
            s_pc_ok = 1;
        }
    }
    {   /* the gloss target is render target 1 only while the bound shader really writes it (a gloss shader that is still compiling is
         * replaced by the generic one for now: no target 1 then, the shine pass sees the default there) */
        int need2 = pc.plx2[2] > 0.0f && s_bind.ps && s_bind.ps != s_ps && s_gl_rtv && gl_srv;
        if (need2 != s_bind.gl) {
            ID3D11RenderTargetView *rt[2];
            rt[0] = s->rtv; rt[1] = s_gl_rtv;
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, need2 ? 2 : 1, rt, z ? z->dsv : NULL);
            s_bind.gl = need2;
        }
        if (need2) {
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 6, 1, &gl_srv);
            s_gl_draws++;
        } else if (pc.plx2[2] > 0.0f)
            s_gl_pend++;
    }
    if (st->trace)
        draw_diag(st, pg, &pc, v, nverts, nidx, s->d.width, s->d.height);

    PROF_MARK(7);
    /* Blend, colour mask. */
    {
        const Nv2aRenderState *rs = &st->rs;
        D3D11_BLEND_DESC bd;
        D3D11_RENDER_TARGET_BLEND_DESC *b = &bd.RenderTarget[0];
        float factor[4];
        uint32_t bc = rs->blend_color;
        UINT8 mask = 0;
        memset(&bd, 0, sizeof bd);
        if (rs->blend_enable && !(rs->blend_src == 1 && rs->blend_dst == 0) && g_gpu_rtest != 5) {
            b->BlendEnable = TRUE;
            b->SrcBlend = blend_factor(rs->blend_src, 0);
            b->DestBlend = blend_factor(rs->blend_dst, 0);
            b->BlendOp = blend_op(rs->blend_eq);
            b->SrcBlendAlpha = blend_factor(rs->blend_src, 1);
            b->DestBlendAlpha = blend_factor(rs->blend_dst, 1);
            b->BlendOpAlpha = b->BlendOp;
        } else {
            b->SrcBlend = b->SrcBlendAlpha = D3D11_BLEND_ONE;
            b->DestBlend = b->DestBlendAlpha = D3D11_BLEND_ZERO;
            b->BlendOp = b->BlendOpAlpha = D3D11_BLEND_OP_ADD;
        }
        if (rs->color_mask & 0x00010000u) mask |= D3D11_COLOR_WRITE_ENABLE_RED;
        if (rs->color_mask & 0x00000100u) mask |= D3D11_COLOR_WRITE_ENABLE_GREEN;
        if (rs->color_mask & 0x00000001u) mask |= D3D11_COLOR_WRITE_ENABLE_BLUE;
        if (rs->color_mask & 0x01000000u) mask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
        b->RenderTargetWriteMask = mask;
        if (rs->blend_src == 0x8003 || rs->blend_src == 0x8004
            || rs->blend_dst == 0x8003 || rs->blend_dst == 0x8004) {
            factor[0] = factor[1] = factor[2] = factor[3] = (float)(bc >> 24) / 255.0f;
        } else {
            factor[0] = (float)((bc >> 16) & 0xFF) / 255.0f;
            factor[1] = (float)((bc >> 8) & 0xFF) / 255.0f;
            factor[2] = (float)(bc & 0xFF) / 255.0f;
            factor[3] = (float)(bc >> 24) / 255.0f;
        }
        {
            ID3D11BlendState *bs = blend_get(&bd);
            if (!s_bind.blend || s_bind.bs != bs || memcmp(factor, s_bind.bf, sizeof factor)) {
                ID3D11DeviceContext_OMSetBlendState(s_ctx, bs, factor, 0xFFFFFFFFu);
                s_bind.blend = 1;
                s_bind.bs = bs;
                memcpy(s_bind.bf, factor, sizeof factor);
            }
        }
    }
    /* Depth and stencil. The software path writes depth whenever the mask
     * is on, testing or not, so "write, no test" is ALWAYS here. */
    {
        const Nv2aRenderState *rs = &st->rs;
        D3D11_DEPTH_STENCIL_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.DepthEnable = (rs->depth_test_enable || rs->depth_write) && z;
        dd.DepthWriteMask = rs->depth_write ? D3D11_DEPTH_WRITE_MASK_ALL
                                            : D3D11_DEPTH_WRITE_MASK_ZERO;
        dd.DepthFunc = (rs->depth_test_enable && g_gpu_rtest != 4) ? cmp_func(rs->depth_func)
                                             : D3D11_COMPARISON_ALWAYS;
        static int no_stencil = -1;
        if (no_stencil < 0)
            no_stencil = getenv("RECOMP_GPU_NO_STENCIL") != NULL;
        dd.StencilEnable = rs->stencil_enable && z && !no_stencil;
        dd.StencilReadMask = (UINT8)rs->stencil_func_mask;
        dd.StencilWriteMask = (UINT8)rs->stencil_write_mask;
        dd.FrontFace.StencilFailOp = stencil_op(rs->stencil_fail);
        dd.FrontFace.StencilDepthFailOp = stencil_op(rs->stencil_zfail);
        dd.FrontFace.StencilPassOp = stencil_op(rs->stencil_zpass);
        dd.FrontFace.StencilFunc = cmp_func(rs->stencil_func);
        dd.BackFace = dd.FrontFace;
        static int no_mark = -1;
        int ao_mark = 0;
        if (no_mark < 0)
            no_mark = getenv("RECOMP_AO_NOMASK") != NULL;
        int gibm = 0;
        if (z && s == s_ao_s)
            gtr_draw(pg ? (uint32_t)pg->nins : 0u, pg ? (uint32_t)pg->nused : 0u,
                     (rs->depth_test_enable ? 1u : 0u) | (rs->depth_write ? 2u : 0u) | (rs->blend_enable ? 4u : 0u) | (rs->stencil_enable ? 8u : 0u)
                     | (rs->color_mask ? 0x10u : 0u) | (g_nv_wpn_pass ? 0x20u : 0u) | (pg ? 0u : 0x40u), nverts, (uint32_t)rs->depth_func);
        if (z && pg && s == s_ao_s && s_ao_done != s_frame && !g_nv_wpn_pass && rs->depth_test_enable && gib_any()) {
            int body = pg->nins == 34 && pg->nused == 5, prop = pg->nins == 32 && pg->nused == 4;
            if (body || prop)
                s_gib_dbg[(body ? 0 : 2) + (rs->depth_write ? 0 : 1)]++;
            if (rs->depth_write) {
                const float *vsz = nv2a_vsh_constant(58), *voz = nv2a_vsh_constant(59);
                int q;
                gdg_frame();
                for (q = 0; q < s_gdg.nvp; q++)
                    if (s_gdg.vz[q][0] == vsz[2] && s_gdg.vz[q][1] == voz[2])
                        break;
                if (q == s_gdg.nvp && q < 4) {
                    s_gdg.vz[q][0] = vsz[2]; s_gdg.vz[q][1] = voz[2];
                    s_gdg.nvp++;
                }
            }
            gibm = (body || prop) && !rs->depth_write;        /* painted but wrote no depth: a chunk behind it must not show through (nv2a_gib.inc uses the mark) */
        }
        if (gibm && !no_mark && !rs->stencil_enable) {
            /* its own bit (0x40, FX_ACTOR_BIT is never written): the generic 0x80 mark of small particle quads must not cut the chunks out */
            ao_mark = 2;
            dd.StencilEnable = TRUE;
            dd.StencilReadMask = 0xFF;
            dd.StencilWriteMask = 0x40u | ((pg->nins == 34 && blood_fx_floor_wall()) ? AO_NOSHADE_BIT : 0u);
            dd.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
            dd.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
            dd.BackFace = dd.FrontFace;
            s_ao_marked++;
        }
        if (!ao_mark && !no_mark && z && pg && s == s_ao_s && s_ao_done != s_frame && !g_nv_wpn_pass
            && pg->nins == 34 && pg->nused == 5 && blood_fx_floor_wall()
            && !rs->stencil_enable && rs->depth_test_enable) {
            /* A SOLDIER'S BODY (skinned, 34 instructions, 5 inputs) drawn before the weapon pass's depth clear: the pools skip these pixels
             * (the dead one lies in his own pool). Same mark as the icons; the depth state of the draw is kept as the game set it. */
            ao_mark = 1;
            dd.StencilEnable = TRUE;
            dd.StencilReadMask = 0xFF;
            dd.StencilWriteMask = AO_NOSHADE_BIT;
            dd.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
            dd.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
            dd.BackFace = dd.FrontFace;
            s_ao_marked++;
        }
        if (!ao_mark && !no_mark && AO_ON && z && s == s_ao_s && s_ao_done != s_frame && s_ao_draws >= 20u && !rs->depth_write && !rs->stencil_enable
            && rs->color_mask && !g_nv_wpn_pass && !(pg && (pg->weapon || pg->hud_k > 0.0f))
            && nverts <= 8u && rs->depth_test_enable && rs->depth_func != 0x207 && rs->depth_func != 0x200) {   /* small quads that are depth-tested (icons, sprites, particles): a third of all draws write no depth, marking big ones (terrain layers, fog, full-screen quads) killed the effects */
            ao_mark = 1;
            dd.StencilEnable = TRUE;
            dd.StencilReadMask = 0xFF;
            dd.StencilWriteMask = AO_NOSHADE_BIT;
            dd.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
            dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;   /* only pixels that really got drawn (passed the depth test) */
            dd.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
            dd.BackFace = dd.FrontFace;
            s_ao_marked++;
        }
        int gib_clr = 0;
        if (z && s == s_ao_s && s_gib_in == s_frame && rs->depth_write && !g_nv_wpn_pass && !rs->stencil_enable && ao_mark != 2 && !(pg && pg->weapon)) {
            /* The chunks were drawn in the stream (0x20 = "a chunk is the topmost thing here"): a solid draw that now passes the depth test over one takes
             * the pixel from it, so it clears the bit (its stencil write is the only change; ref 0x80 or 0 has no 0x20 bit). gib_strip then leaves
             * that pixel's depth alone. */
            gib_clr = 1;
            if (ao_mark) {
                dd.StencilWriteMask |= 0x20u;
            } else {
                dd.StencilEnable = TRUE;
                dd.StencilReadMask = 0xFF;
                dd.StencilWriteMask = 0x20u;
                dd.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
                dd.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
                dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
                dd.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
                dd.BackFace = dd.FrontFace;
            }
        }
        {
            /* Keep the AO mark independent. Only mark depth-tested, visible
             * skinned bodies and rigid props; game stencil operations win. */
            UINT ref = ao_mark == 2 ? (0x40u | ((pg->nins == 34 && blood_fx_floor_wall()) ? AO_NOSHADE_BIT : 0u)) : ao_mark ? AO_NOSHADE_BIT : (rs->stencil_ref & 0xFF);
            if (gib_clr && !ao_mark)
                ref = 0;
            int actor=pg && !g_nv_wpn_pass && !pg->weapon &&
                ((pg->nins==34 && pg->nused==5) || (pg->nins==32 && pg->nused==4));
            if (0 && z && s==fx_scene && !s_pd_late_ok &&
                !rs->stencil_enable && rs->depth_test_enable &&
                (actor || (s_pd_mid && rs->depth_write))){
                dd.StencilEnable=TRUE;
                dd.StencilReadMask=0xff;
                dd.StencilWriteMask=(UINT8)((ao_mark?AO_NOSHADE_BIT:0)|FX_ACTOR_BIT);
                dd.FrontFace.StencilFailOp=dd.FrontFace.StencilDepthFailOp=D3D11_STENCIL_OP_KEEP;
                dd.FrontFace.StencilPassOp=D3D11_STENCIL_OP_REPLACE;
                dd.FrontFace.StencilFunc=D3D11_COMPARISON_ALWAYS;
                dd.BackFace=dd.FrontFace;
                ref=(ao_mark?AO_NOSHADE_BIT:0)|(actor?FX_ACTOR_BIT:0);
                s_ao_marked++;
            }
            ID3D11DepthStencilState *ds = dss_get(&dd);
            if (!s_bind.dss || s_bind.ds != ds || s_bind.sref != ref) {
                ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, ds, ref);
                s_bind.dss = 1;
                s_bind.ds = ds;
                s_bind.sref = ref;
            }
        }
    }

    PROF_MARK(8);
    if (s_bind.pipe != (pg ? 2 : 1)) {
        /* 1: vertices already transformed (s_vs); 2: the program (s_vs_prog). */
        UINT off = 0;
        if (pg) {
            ID3D11Buffer *cbs[3];
            cbs[0] = s_cb_prog; cbs[1] = s_cb_const; cbs[2] = s_cb_draw;
            ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
            ID3D11DeviceContext_VSSetShader(s_ctx, s_vsp_bound = vs_own ? vs_own : s_vs_prog, NULL, 0);
            ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 2, 3, cbs);
            ID3D11DeviceContext_VSSetShaderResources(s_ctx, 0, 1, &s_vin_srv);
        } else {
            ID3D11DeviceContext_IASetInputLayout(s_ctx, s_il);
            ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &s_vb, &stride, &off);
            ID3D11DeviceContext_VSSetShader(s_ctx, s_vs, NULL, 0);
        }
        ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (s_ib)
            ID3D11DeviceContext_IASetIndexBuffer(s_ctx, s_ib, DXGI_FORMAT_R32_UINT, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_cb_vs);
        ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_cb_ps);
        s_bind.ps = NULL;
        ID3D11DeviceContext_RSSetState(s_ctx, s_rs);
        s_bind.pipe = pg ? 2 : 1;
        if (!pg)
            s_vsp_bound = NULL;
        s_bind.vin = pg ? 1 : 0;
        s_bind.ib = s_ib ? 1 : 0;
    }
    if (pg && s_vsp_bound != (vs_own ? vs_own : s_vs_prog))
        ID3D11DeviceContext_VSSetShader(s_ctx, s_vsp_bound = vs_own ? vs_own : s_vs_prog, NULL, 0);
    if (pg && s_bind.vin != 1 + geo_v) {
        ID3D11DeviceContext_VSSetShaderResources(s_ctx, 0, 1, geo_v ? &s_geo_srv : &s_vin_srv);
        s_bind.vin = 1 + geo_v;
    }
    if (idx && s_bind.ib != 1 + geo_i) {
        ID3D11DeviceContext_IASetIndexBuffer(s_ctx, geo_i ? s_geo_ib : s_ib, DXGI_FORMAT_R32_UINT, 0);
        s_bind.ib = 1 + geo_i;
    }

    zpass_set(st->zpass);
    {
        static int chk = -1;
        if (chk < 0)
            chk = getenv("RECOMP_GPU_CHECK_BIND") != NULL;
        if (chk)
            bind_check();
    }
    PROF_MARK(9);
    if (s_gp_cur >= 0) {                                 /* [GPUT]: what kind of draw this is */
        int big = s->d.width >= 600 && s->d.height >= 400 && s->d.width * 10 > s->d.height * 12, c;
        if (!big) c = GP_SMALL;
        else if (pg && pg->hud_k > 0.0f) c = GP_HUD;
        else if (pc.wpn[0] >= 2.0f) c = GP_BODY_WET;
        else if (pc.wpn[0] > 0.0f) c = GP_GUN_LIT;
        else if (g_nv_wpn_pass || (pg && pg->weapon)) c = GP_GUN;
        else if (!pg || s_world_over == s_frame) c = GP_HUD;
        else if (pc.plx1[3] < 0.0f) c = GP_TREE;
        else if (pg->nins == 34 && pg->nused == 5) c = GP_BODY;
        else if (st->rs.blend_enable && !st->rs.depth_write) c = GP_BLEND;
        else if (pc.plx1[1] > 0.0f) c = pc.plx2[2] > 0.0f ? GP_WORLD_BOTH : GP_WORLD_PLX;
        else if (pc.plx2[2] > 0.0f) c = GP_WORLD_GLOSS;
        else if (pc.plx2[3] > 0.0f) c = GP_WORLD_PBR;
        else c = GP_WORLD;
        gp_set(c);
    }
    if (idx) {
        ID3D11DeviceContext_DrawIndexed(s_ctx, nidx, geo_i ? s_geo->ibase : s_ib_pos / 4u, (INT)first);
        if (!geo_i)
            s_ib_pos += nidx * 4u;
        if (pg && s_cap_out && s_so_gs && nverts <= SO_MAX_VERTS) {
            /* The same vertices once more, as points into the stream-out
             * buffer, and back to the executor (nv2a_gpu_program_capture). */
            UINT off = 0;
            D3D11_MAPPED_SUBRESOURCE cm;
            ID3D11DeviceContext_GSSetShader(s_ctx, s_so_gs, NULL, 0);
            ID3D11DeviceContext_SOSetTargets(s_ctx, 1, &s_so_buf, &off);
            ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
            ID3D11DeviceContext_Draw(s_ctx, nverts, 0);
            ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_SOSetTargets(s_ctx, 0, NULL, NULL);
            ID3D11DeviceContext_GSSetShader(s_ctx, NULL, NULL, 0);
            ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_so_stage,
                                             (ID3D11Resource *)s_so_buf);
            if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_so_stage,
                                                  0, D3D11_MAP_READ, 0, &cm))) {
                memcpy(s_cap_out, cm.pData, (size_t)nverts * SO_FLOATS * 4);
                ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_so_stage, 0);
            }
            s_cap_out = NULL;
        }
    } else
        ID3D11DeviceContext_Draw(s_ctx, nverts, first);
    PROF_MARK(10);
    s_st.draws++;
    /* RECOMP_GPU_PIXWATCH=x,y in a traced frame: after every draw into a
     * surface that covers the pixel, read it back and say when it changed --
     * printed before the batch's [FTRACE] line, so the batch that drew a
     * wrong pixel is the one that follows. */
    if (st->trace) {
        static int px = -2, py;
        static uint32_t last = 0xDEADBEEFu;
        static ID3D11Texture2D *one;
        if (px == -2) {
            const char *pw = getenv("RECOMP_GPU_PIXWATCH");
            px = -1;
            if (pw)
                sscanf(pw, "%d,%d", &px, &py);
        }
        if (px >= 0 && (uint32_t)px < s->d.width && (uint32_t)py < s->d.height
            && s->d.width >= 320) {
            D3D11_BOX box;
            D3D11_MAPPED_SUBRESOURCE pm;
            if (!one) {
                D3D11_TEXTURE2D_DESC td;
                memset(&td, 0, sizeof td);
                td.Width = td.Height = 1;
                td.MipLevels = td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_STAGING;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &one);
            }
            box.left = (UINT)px; box.right = (UINT)px + 1;
            box.top = (UINT)py; box.bottom = (UINT)py + 1;
            box.front = 0; box.back = 1;
            if (one) {
                ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)one, 0, 0, 0, 0,
                                                          (ID3D11Resource *)s->tex, 0, &box);
                if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)one, 0,
                                                      D3D11_MAP_READ, 0, &pm))) {
                    uint32_t v = *(const uint32_t *)pm.pData;
                    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)one, 0);
                    if (v != last) {
                        fprintf(stderr, "[GPU-PIX] %d,%d on %08X now %08X (was %08X)\n",
                                px, py, s->d.va, v, last);
                        last = v;
                    }
                }
            }
        }
    }
    /* RECOMP_GPU_REDWATCH in a traced frame (F9): after every draw into a
     * screen-sized surface, count its strongly red pixels and say when a
     * draw added a lot of them -- printed before that batch's [FTRACE]
     * line. For the red ribbons and rails: which batch, so its program and
     * inputs can be looked at. One read-back per draw, one frame only. */
    if (st->trace && s->d.width >= 320 && !s->d.swizzled) {
        static int on = -1;
        static uint32_t last_va, last_n;
        static ID3D11Texture2D *full;
        static UINT fw, fh;
        if (on < 0)
            on = getenv("RECOMP_GPU_REDWATCH") != NULL;
        if (on) {
            D3D11_MAPPED_SUBRESOURCE pm;
            uint32_t x, y, n = 0;
            if (full && (fw != s->d.width || fh != s->d.height)) {
                ID3D11Texture2D_Release(full);
                full = NULL;
            }
            if (!full) {
                D3D11_TEXTURE2D_DESC td;
                ID3D11Texture2D_GetDesc(s->tex, &td);
                td.Usage = D3D11_USAGE_STAGING;
                td.BindFlags = 0;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                td.MiscFlags = 0;
                ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &full);
                fw = s->d.width;
                fh = s->d.height;
            }
            if (full) {
                ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)full,
                                                 (ID3D11Resource *)s->tex);
                if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)full, 0,
                                                      D3D11_MAP_READ, 0, &pm))) {
                    for (y = 0; y < fh; y++) {
                        const uint8_t *row = (const uint8_t *)pm.pData + (size_t)y * pm.RowPitch;
                        for (x = 0; x < fw; x++) {
                            const uint8_t *px = row + x * 4;   /* B G R A */
                            if (px[2] > 120 && px[2] > 3 * px[1] && px[2] > 3 * px[0])
                                n++;
                        }
                    }
                    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)full, 0);
                    if (s->d.va == last_va && n > last_n + 64)
                        fprintf(stderr, "[REDWATCH] surface %08X: +%u red pixels"
                                " (%u now) from the batch below\n",
                                s->d.va, n - last_n, n);
                    last_va = s->d.va;
                    last_n = n;
                }
            }
        }
    }
    /* Hand the driver its queue every few batches: left to itself it holds
     * a whole frame of work until the flip's read-back asks for it, and
     * then the GPU starts only when the CPU has already stopped to wait. */
    {
        /* RECOMP_GPU_FLUSH_EVERY (default 1024): each Flush is a submission
         * to the kernel, and at 16 one frame of ~650 draws paid for 40. */
        static unsigned since_flush, every;
        if (!every) {
            const char *e = getenv("RECOMP_GPU_FLUSH_EVERY");
            every = e && atoi(e) > 0 ? (unsigned)atoi(e) : 1024u;
        }
        if (++since_flush >= every) {
            since_flush = 0;
            ID3D11DeviceContext_Flush(s_ctx);
        }
    }
    s->dirty = 1;
    PROF_MARK(11);
}

static void pool_early(GpuSurf *cs, GpuDepth *z);
static void gib_draw(GpuSurf *cs, GpuDepth *z);     /* nv2a_gib.inc */
static void gib_pre(GpuSurf *cs, GpuDepth *z);      /* nv2a_gib.inc */
static void gib_warm(void);                         /* nv2a_gib.inc */

void nv2a_gpu_clear(const Nv2aGpuSurface *d, uint32_t zeta_va, uint32_t flags,
                    uint32_t argb, float depth01, uint32_t stencil,
                    uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    GpuSurf *s;
    if (s_on <= 0)
        return;
    if (g_netplay_view>=5 && h>=478 && x>=318 && x+w<=322) return;
    if (g_netplay_view && w>=638 && y>=238 && y+h<=242) return;
    Nv2aGpuSurface full;
    if (g_netplay_view && w>=318 && w<=322 && h>=236 && h<=242) {
        if (g_online_return || 5+(x>160)+2*(y>120)!=g_netplay_view) return;
        full=*d; full.width=w=640; full.height=h=480;
        d=&full; x=y=0;
    } else if (g_netplay_view && w==640 && h>=236 && h<=242) {
        if (g_online_return || (y>120 ? 2 : 1)!=g_netplay_view) return;
        full=*d;
        full.height=480;
        d=&full;
        h=480;
        y=0;
    }
    s = surf_get(d);
    if (!s)
        return;
    {
        GpuDepth *z0 = NULL;
        int world_clear;
        if (flags & 1) {
            gib_warm();
            if (s == s_ao_s) {
                gdg_frame();
                if (s_gdg.nclr < 4) s_gdg.draws[s_gdg.nclr] = s_ao_draws;
                s_gdg.nclr++;
                gtr_event(1u, 0u);
                if (s_gib_in == s_frame)
                    gib_strip(depth_get(zeta_va, s->d.width, s->d.height));   /* before the depth copy, the pools and the shading passes read it */
            }
        }
        /* THE CLEAR THAT ENDS THE WORLD. The game clears the depth twice: once after a handful of backdrop draws (7), then after the world, before
         * the weapon. Only the second one counts: 20 or more solid draws, or the second clear of the frame (looking up, few draws). */
        world_clear = (flags & 1) && s == s_ao_s && (s_ao_draws >= 20u || s_gdg.nclr >= 2);
        if (world_clear && game_crate_active()) {               /* a frame with no border in the stream: the crate goes in before the depth is copied */
            GpuDepth *zc = depth_get(zeta_va, s->d.width, s->d.height);
            if (zc)
                { int gp_ = gp_push(GP_CRATE); crate_world_draw(s, zc, 0); gp_set(gp_); }
        }
        if ((flags & 1) && nv2a_gpu_pd_on()) {
            /* WORLD DEPTH COPY + BLOOD POOLS: before the AO run (which wipes the stencil marks the pools need to skip the soldiers and icons) */
            z0 = depth_get(zeta_va, s->d.width, s->d.height);
            if (z0) {
                s_pd_cap_ok = 0;
                { int gp_ = gp_push(GP_GIBS); gib_pre(s, z0); gp_set(gp_); }                                 /* GIBS: is this the clear that follows the world? (the copy below resets the count) */
                { int gp_ = gp_push(GP_DEPTHCOPY); pd_capture(z0); gp_set(gp_); }
                if (s_pd_cap_ok) {
                    s_drop_depth_valid = 1;
                    s_drop_marks = s_ao_marked && s == s_ao_s && fx_stencil;
                }
                if (s_pd_cap_ok && s_pd_on)
                    { int gp_ = gp_push(GP_POOL); pool_early(s, z0); gp_set(gp_); }                          /* on the floor before the soldiers and the weapon are drawn */
            }
        }
        if (AO_ON && (flags & 1) && s == s_ao_s && s_ao_draws && s_ao_done != s_frame) {
            /* AMBIENT OCCLUSION: the game clears the depth before the weapon pass (the marker comes after, the plane is empty by then):
             * the world's depth is complete right now */
            { int gp_ = gp_push(GP_AO); ao_run(2); gp_set(gp_); }
        }
        if (world_clear) {
            s_world_over = s_frame;
        }
        if (z0)
            { int gp_ = gp_push(GP_GIBS); gib_draw(s, z0); gp_set(gp_); }    /* GIBS: after the shading passes, so the game does not take them for solid walls and shade the floor round them */
    }
    if (flags & 0xF0) {
        float c[4];
        uint32_t px = argb;      /* A8R8G8B8 whatever the surface format */
        c[0] = (float)((px >> 16) & 0xFF) / 255.0f;
        c[1] = (float)((px >> 8) & 0xFF) / 255.0f;
        c[2] = (float)(px & 0xFF) / 255.0f;
        c[3] = (float)(px >> 24) / 255.0f;
        if (x + w > s->d.width) w = x < s->d.width ? s->d.width - x : 0;
        if (y + h > s->d.height) h = y < s->d.height ? s->d.height - y : 0;
        if (x == 0 && y == 0 && w == s->d.width && h == s->d.height) {
            ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s->rtv, c);
        } else if (w && h && s_ctx1) {
            D3D11_RECT r;
            r.left = SC_X(x); r.top = SC_Y(y);
            r.right = SC_X(x + w); r.bottom = SC_Y(y + h);
            ID3D11DeviceContext1_ClearView(s_ctx1, (ID3D11View *)s->rtv, c, &r, 1);
        }
        s->dirty = 1;
    }
    if (flags & 0x3) {
        GpuDepth *z = depth_get(zeta_va, s->d.width, s->d.height);
        UINT f = ((flags & 1) ? D3D11_CLEAR_DEPTH : 0)
               | ((flags & 2) ? D3D11_CLEAR_STENCIL : 0);
        if (z && (flags & 1) && s_ao_marked && s == s_ao_s) {   /* the no-shade marks (AO_NOSHADE_BIT) go with the old picture's depth */
            if (!(flags & 2)) { f |= D3D11_CLEAR_STENCIL; stencil = 0; }
            s_ao_marked = 0;
        }
        if (z)
            ID3D11DeviceContext_ClearDepthStencilView(s_ctx, z->dsv, f, depth01,
                                                      (UINT8)stencil);
    }
}


void nv2a_gpu_draw(const Nv2aGpuState *st, const Nv2aGpuVertex *v,
                   uint32_t nverts)
{
    draw_common(st, v, nverts, NULL, 0, NULL);
}

void nv2a_gpu_draw_indexed(const Nv2aGpuState *st, const Nv2aGpuVertex *v,
                           uint32_t nverts, const uint32_t *idx, uint32_t nidx)
{
    draw_common(st, v, nverts, idx, nidx, NULL);
}

/* LOST DETECTOR v2, layer 3 (diagnostic, no keys): every program draw is noted under (texture, vertex count, index count, first
 * vertex's object-space position). A draw seen 30+ frames and then gone 10+ frames, last seen 30..150 view-depth units away
 * (clip w of its first vertex, run through the CPU vertex interpreter), whose depth rose 5+ over the last ~120 frames (the
 * player walks away) while the camera did not turn (nv2a_gpu_census_cam: every axis within 5 degrees), is logged once as
 * [LOST] GPU, and as [BACK] GPU when it returns. The game side sends the camera and the settings text every frame. */
#define CEN_N 16384
typedef struct {
    uint64_t key;
    uint32_t first, last, seen, win, nverts, nidx;
    uintptr_t tex;
    float d, d_a, d_b, v0[3], col[9];
    unsigned char rep, hasb;
} CenEnt;
static CenEnt s_cen[CEN_N];
static float s_cen_col[9], s_cen_pos[3];
static int s_cen_have;
static char s_cen_cfg[200];
static uint32_t s_cen_frame, s_cen_keys, s_cen_lost, s_cen_draws_tot, s_cen_lines;

void nv2a_gpu_census_cam(const float *col9, const float *pos3, const char *cfg)
{
    memcpy(s_cen_col, col9, sizeof s_cen_col);
    memcpy(s_cen_pos, pos3, sizeof s_cen_pos);
    s_cen_have = 1;
    if (cfg) {
        strncpy(s_cen_cfg, cfg, sizeof s_cen_cfg - 1);
        s_cen_cfg[sizeof s_cen_cfg - 1] = 0;
    }
}

void nv2a_gpu_census_stats(uint32_t *keys, uint32_t *lost, uint32_t *draws_tot)
{
    *keys = s_cen_keys;
    *lost = s_cen_lost;
    *draws_tot = s_cen_draws_tot;
}

static float cen_min_dot(const float *a, const float *b)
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

static void cen_scan(void)
{
    uint32_t f = s_frame;
    int i;
    for (i = 0; i < CEN_N; i++) {
        CenEnt *e = &s_cen[i];
        float dot, rose;
        if (!e->key || e->rep != 0 || e->last + 10u > f)
            continue;
        if (e->last + 300u < f) {
            e->rep = 3;
            continue;
        }
        if (e->seen < 30 || e->d < 30.0f || e->d > 150.0f || !e->hasb)
            continue;
        rose = e->d - e->d_b;
        if (rose < 5.0f)
            continue;
        dot = cen_min_dot(e->col, s_cen_col);
        if (dot < 0.9962f)
            continue;
        e->rep = 1;
        s_cen_lost++;
        if (s_cen_lines < 6000) {
            s_cen_lines++;
            fprintf(stderr, "[LOST] GPU frame %u tex %llX nverts %u nidx %u v0 %.2f %.2f %.2f lastdepth %.1f rose %.1f seen %u gone %u frames camdot %.4f | %s\n",
                    (unsigned)f, (unsigned long long)e->tex, (unsigned)e->nverts, (unsigned)e->nidx, (double)e->v0[0], (double)e->v0[1],
                    (double)e->v0[2], (double)e->d, (double)rose, (unsigned)e->seen, (unsigned)(f - e->last), (double)dot, s_cen_cfg);
        }
    }
}

static void cen_note(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t nverts, uint32_t nidx)
{
    float in[NV2A_VSH_INPUTS][4];
    Nv2aVshOutput out;
    const float *p;
    uint64_t k;
    uint32_t u[3], h, n, r;
    CenEnt *e = NULL;
    uintptr_t tid;
    float d;
    if (!pg || !pg->vin || !pg->nused || !s_cen_have || pg->slot[0] >= pg->nused)
        return;
    if (s_cen_frame != s_frame) {
        s_cen_frame = s_frame;
        cen_scan();
    }
    s_cen_draws_tot++;
    if (nv2a_vsh_cxt_write())
        return;
    memset(in, 0, sizeof in);
    for (r = 0; r < NV2A_VSH_INPUTS && r < 16; r++)
        if (pg->slot[r] < pg->nused)
            memcpy(in[r], pg->vin[pg->slot[r]], 16);
    if (!nv2a_vsh_run((const float (*)[4])in, &out))
        return;
    d = out.pos[3];
    if (!(d > 0.0f) || d > 5000.0f)
        return;
    p = in[0];
    memcpy(u, p, 12);
    k = 1469598103934665603ull;
    tid = st->tex[0].valid ? ((uintptr_t)st->tex[0].slot << 20) ^ (uintptr_t)(st->tex[0].lv_w ? st->tex[0].lv_w[0] : 0) ^ ((uintptr_t)(st->tex[0].lv_h ? st->tex[0].lv_h[0] : 0) << 10) : 0;
    k = (k ^ (uint64_t)tid) * 1099511628211ull;
    k = (k ^ nverts) * 1099511628211ull;
    k = (k ^ nidx) * 1099511628211ull;
    k = (k ^ u[0]) * 1099511628211ull;
    k = (k ^ u[1]) * 1099511628211ull;
    k = (k ^ u[2]) * 1099511628211ull;
    if (!k)
        k = 1;
    h = (uint32_t)(k >> 7) & (CEN_N - 1u);
    for (n = 0; n < 64; n++, h = (h + 1u) & (CEN_N - 1u)) {
        CenEnt *c = &s_cen[h];
        if (!c->key) {
            c->key = k;
            c->tex = tid;
            c->nverts = nverts;
            c->nidx = nidx;
            memcpy(c->v0, p, 12);
            s_cen_keys++;
            e = c;
            break;
        }
        if (c->key == k) {
            e = c;
            break;
        }
    }
    if (!e)
        return;
    if (e->last == s_frame)
        return;
    if (e->last && s_frame > e->last + 3u)
        e->seen = 0;
    if (e->rep == 1 && s_cen_lines < 6000) {
        s_cen_lines++;
        fprintf(stderr, "[BACK] GPU frame %u tex %llX nverts %u nidx %u now depth %.1f (was lost at %.1f)\n", (unsigned)s_frame,
                (unsigned long long)e->tex, (unsigned)e->nverts, (unsigned)e->nidx, (double)d, (double)e->d);
        e->rep = 2;
    } else if (e->rep == 2 || e->rep == 3) {
        e->rep = 0;
    }
    e->last = s_frame;
    e->seen++;
    e->d = d;
    if (e->win == 0) {
        e->d_a = d;
        e->win = s_frame;
    } else if (s_frame - e->win >= 120u) {
        e->d_b = e->d_a;
        e->hasb = 1;
        e->d_a = d;
        e->win = s_frame;
    }
    memcpy(e->col, s_cen_col, sizeof e->col);
}

void nv2a_gpu_draw_program(const Nv2aGpuState *st, const Nv2aGpuProgram *pg,
                           uint32_t nverts, const uint32_t *idx, uint32_t nidx)
{
    g_dbg_dret = 11;
    if (!nv2a_gpu_program_ok() || !nidx)
        return;
    cen_note(st, pg, nverts, nidx);
    draw_common(st, NULL, nverts, idx, nidx, pg);
    s_cap_out = NULL;
}

int nv2a_gpu_program_capture(float *out)
{
    if (!s_so_gs)
        return 0;
    s_cap_out = out;
    return 1;
}

/* ---- presenting straight from the GPU ------------------------------------
 *
 * The flip used to read the finished frame back into guest memory (a copy to
 * a staging texture and a Map that waits for the GPU to finish the frame),
 * convert it, and hand it to the window thread, which drew it with GDI's
 * StretchDIBits -- a stall on the executor every frame and most of a core on
 * the window thread. Here the surface the title flipped is drawn into a swap
 * chain on the same window, letterboxed and filtered by the GPU, and the
 * guest copy is left dirty: anything that does read those bytes
 * (nv2a_gpu_sync_range) still gets them read back on demand.
 * RECOMP_GPU_PRESENT=0 goes back to the old path. */
#include <dxgi1_2.h>

static IDXGISwapChain1 *s_sc;
static ID3D11RenderTargetView *s_sc_rtv;
static UINT s_sc_w, s_sc_h;
static ID3D11VertexShader *s_blit_vs;
static ID3D11PixelShader *fx_scene_ps;
static ID3D11PixelShader *s_blit_ps;
static ID3D11SamplerState *s_blit_smp;
static ID3D11Buffer *s_blit_cb;
static ID3D11Buffer *s_grade_cb;        /* b1 of the present shaders: contrast, brightness, 1/gamma, on flag */
static int s_present_state = -1;       /* -1 not tried, 0 off/failed, 1 up */

static const char k_blit_hlsl[] =
    "cbuffer B : register(b0) { float4 uvmax; };\n"
    "Texture2D t : register(t0);\n"
    "SamplerState s : register(s0);\n"
#define LIGHT_FX_SHADER
#include "light_effects.inl"
#undef LIGHT_FX_SHADER
    "float3 gr(float3 c)\n"
    "{\n"
    "    if (grade.w < 0.5) return c;\n"
    "    float l = dot(c, float3(0.299, 0.587, 0.114));\n"
    "    c = lerp(float3(l, l, l), c, grade2.x);\n"
    "    c = (c - 0.5) * grade.x + 0.5 + grade.y;\n"
    "    return pow(saturate(c), grade.z);\n"
    "}\n"
    "void vs(uint id : SV_VertexID, out float4 p : SV_Position,\n"
    "        out float2 uv : TEXCOORD0)\n"
    "{\n"
    "    float2 q = float2((id << 1) & 2, id & 2);\n"
    "    p = float4(q * float2(2, -2) + float2(-1, 1), 0, 1);\n"
    "    uv = q * uvmax.xy + uvmax.zw;\n"
    "}\n"
    "float4 ps(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    return float4(gr(t.Sample(s, uv).rgb), 1);\n"
    "}\n"
    "float4 pscopy(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    return t.Sample(s, uv);\n"
    "}\n"
    /* Integrate each footprint before finding peaks. One bilinear tap could sample
     * either a window frame or a lit pane on consecutive frames of a slow pan. */
    "Texture2D<float> worldDepth : register(t1);\n"
    "float4 psenv(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float2 a = (ddx(uv)+ddy(uv))*0.25, b = (ddx(uv)-ddy(uv))*0.25;\n"
    "    float4 c = 0.25*(t.SampleLevel(s,uv+a,0)+t.SampleLevel(s,uv-a,0)\n"
    "                  +t.SampleLevel(s,uv+b,0)+t.SampleLevel(s,uv-b,0));\n"
    "    uint w,h; worldDepth.GetDimensions(w,h);\n"
    "    float z = worldDepth.Load(int3(uv*float2(w,h),0));\n"
    "    float metres = -uvmax.w / max(uvmax.z-z,0.000001);\n"
    "    c.a = z>0 && z<1 ? saturate(1.0-metres/16.0) : 0;\n"
    "    return c;\n"
    "}\n"
    /* FXAA (after T. Lottes' FXAA 2): find the edge direction from the luma of the four corners and blend
     * along it, falling back to the narrower blend when the wide one leaves the local luma range. */
    "float lum(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
    "float4 psfxaa(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    uint tw, th; t.GetDimensions(tw, th);\n"
    "    float2 px = 1.0 / float2(tw, th);\n"
    "    float2 lo = uvmax.zw + px * 0.5, hi = uvmax.zw + uvmax.xy - px * 0.5;\n"
    "    float3 cM = t.SampleLevel(s, clamp(uv, lo, hi), 0).rgb;\n"
    "    float3 cNW = t.SampleLevel(s, clamp(uv + float2(-1, -1) * px, lo, hi), 0).rgb;\n"
    "    float3 cNE = t.SampleLevel(s, clamp(uv + float2( 1, -1) * px, lo, hi), 0).rgb;\n"
    "    float3 cSW = t.SampleLevel(s, clamp(uv + float2(-1,  1) * px, lo, hi), 0).rgb;\n"
    "    float3 cSE = t.SampleLevel(s, clamp(uv + float2( 1,  1) * px, lo, hi), 0).rgb;\n"
    "    float lM = lum(cM), lNW = lum(cNW), lNE = lum(cNE), lSW = lum(cSW), lSE = lum(cSE);\n"
    "    float lmin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));\n"
    "    float lmax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));\n"
    "    if (lmax - lmin < max(0.0312, lmax * 0.125))\n"
    "        return float4(gr(cM), 1);\n"
    "    float2 dir;\n"
    "    dir.x = -((lNW + lNE) - (lSW + lSE));\n"
    "    dir.y =  ((lNW + lSW) - (lNE + lSE));\n"
    "    float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);\n"
    "    float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);\n"
    "    dir = clamp(dir * rcpMin, -8.0, 8.0) * px;\n"
    "    float3 a1 = t.SampleLevel(s, clamp(uv + dir * (1.0 / 3.0 - 0.5), lo, hi), 0).rgb;\n"
    "    float3 a2 = t.SampleLevel(s, clamp(uv + dir * (2.0 / 3.0 - 0.5), lo, hi), 0).rgb;\n"
    "    float3 rgbA = 0.5 * (a1 + a2);\n"
    "    float3 b1 = t.SampleLevel(s, clamp(uv - dir * 0.5, lo, hi), 0).rgb;\n"
    "    float3 b2 = t.SampleLevel(s, clamp(uv + dir * 0.5, lo, hi), 0).rgb;\n"
    "    float3 rgbB = rgbA * 0.5 + 0.25 * (b1 + b2);\n"
    "    float lB = lum(rgbB);\n"
    "    return float4(gr((lB < lmin || lB > lmax) ? rgbA : rgbB), 1);\n"
    "}\n"
    /* A whole page the game side painted (BGRA): drawn over the picture with one alpha for the lot. */
    "float4 psbm(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float4 c = t.Sample(s, uv);\n"
    "    return float4(c.rgb, uvmax.z < 0.0f ? c.a : uvmax.w);\n"   /* z < 0: the page's own alpha (its pieces) */
    "}\n";

static ID3DBlob *compile_blit(const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = fxc_compile(k_blit_hlsl, sizeof k_blit_hlsl - 1, "nv2a_blit",
                            NULL, NULL, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] blit %s: compile failed (0x%08lX)\n%s\n",
                entry, (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    return code;
}

/* The blit shaders and their state, for presenting and for scaling. */
static ID3D11PixelShader *s_copy_ps;
static ID3D11PixelShader *s_env_downsample_ps;
static ID3D11PixelShader *s_fxaa_ps;      /* optional: left NULL when it does not compile */
static ID3D11SamplerState *s_point_smp;

static int blit_init(void)
{
    static int state = -1;
    ID3DBlob *b;
    HRESULT hr;
    if (state >= 0)
        return state;
    state = 0;
    if (!(b = compile_blit("vs", "vs_4_0")))
        return 0;
    hr = ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                         ID3D10Blob_GetBufferSize(b), NULL, &s_blit_vs);
    ID3D10Blob_Release(b);
    if (FAILED(hr) || !(b = compile_blit("ps", "ps_4_0")))
        return 0;
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                        ID3D10Blob_GetBufferSize(b), NULL, &s_blit_ps);
    ID3D10Blob_Release(b);
    if (FAILED(hr) || !(b = compile_blit("pscopy", "ps_4_0")))
        return 0;
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                        ID3D10Blob_GetBufferSize(b), NULL, &s_copy_ps);
    ID3D10Blob_Release(b);
    if (FAILED(hr))
        return 0;
    if ((b = compile_blit("psoptics", "ps_4_0")) != NULL) {
        if(FAILED(ID3D11Device_CreatePixelShader(s_dev,ID3D10Blob_GetBufferPointer(b),
            ID3D10Blob_GetBufferSize(b),NULL,&fx_scene_ps))) fx_scene_ps=NULL;
        ID3D10Blob_Release(b);
    }
    if ((b = compile_blit("psenv", "ps_4_0")) != NULL) {
        if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                                  ID3D10Blob_GetBufferSize(b), NULL, &s_env_downsample_ps)))
            s_env_downsample_ps = NULL;
        ID3D10Blob_Release(b);
    }
    if ((b = compile_blit("psfxaa", "ps_4_0")) != NULL) {
        if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                                  ID3D10Blob_GetBufferSize(b), NULL, &s_fxaa_ps)))
            s_fxaa_ps = NULL;
        ID3D10Blob_Release(b);
    }
    {
        D3D11_SAMPLER_DESC smp;
        D3D11_BUFFER_DESC bd;
        memset(&smp, 0, sizeof smp);
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        smp.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &smp, &s_blit_smp)))
            return 0;
        smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &smp, &s_point_smp)))
            return 0;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = 16;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_blit_cb)))
            return 0;
        bd.ByteWidth = FX_CB_FLOATS*sizeof(float);
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_grade_cb)))
            s_grade_cb = NULL;      /* unbound b1 reads zeros: the on flag is 0, so no grade */
    }
    state = 1;
    return 1;
}

/* src stretched over all of dst (w x h), alpha kept: point sampling to
 * enlarge (each guest pixel a solid block, as the CPU drew it), linear to
 * shrink (2x and 4x average whole blocks). */
static int scale_blit(ID3D11ShaderResourceView *src, ID3D11RenderTargetView *dst,
                      UINT w, UINT h, int linear)
{
    static const float uv[4] = { 1, 1, 0, 0 };
    ID3D11ShaderResourceView *none = NULL;
    D3D11_VIEWPORT vp;
    if (!blit_init())
        return 0;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_blit_cb, 0, NULL, uv, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &dst, NULL);
    vp.TopLeftX = 0; vp.TopLeftY = 0;
    vp.Width = (float)w; vp.Height = (float)h;
    vp.MinDepth = 0; vp.MaxDepth = 1;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_copy_ps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &src);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, linear ? &s_blit_smp : &s_point_smp);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    bind_forget();
    return 1;
}

/* ---- WEAPON LIGHTING: state, environment copy, constants (the shader is k_wpn_hlsl, near the top) ------------------------------ */
#define ENV_W 256
#define ENV_H 144
#define WPN_BLOOD_N 8
#include "wpn_reflections.h"
#include "wpn_world.h"
typedef struct { float wp0[4], wp1[4], wp2[4], wp3[4], bl[WPN_BLOOD_N][4], bs[WPN_BLOOD_N][4], wl0[4], wl1[4], wp4[4], ws0[4], ws1[4], ws2[WR_N][4], ws3[WR_N][4], wp5[4], wrR[3][4], sunDir[4], sunRGB[4], mosin[4]; } WpnCB;
typedef struct { int used; double t0; float x, y, size, seed, str; } WpnBlood;   /* one splatter: a hit */
static volatile int s_wpn_dirt[3] = { 2, 2, 2 };   /* blood [0], dust [1], rain drops [2]: each its own setting, 0 off, 1 low, 2 medium, 3 high */
static float s_wpn_tan_h = 0.70f, s_wpn_tan_v = 0.525f;
static volatile float s_wpn_dust, s_wpn_wet, s_wpn_hwet;   /* s_wpn_hwet: the hands' own wetness, slower than the gun's (skin and cloth soak it in over tens of seconds) */
static WpnBlood s_wpn_bl[WPN_BLOOD_N];
static float s_wpn_bcol[3] = { 0.40f, 0.027f, 0.022f };   /* the blood colour setting (set by the game side) */
static volatile float s_wpn_off[2];                       /* where the gun sits on the screen now, in view units (sway, run pose) */
static double s_wpn_now_s;                                /* seconds, updated at every flip */
static unsigned s_wpn_rng = 0x1234567u;
static volatile LONG s_wpn_rain_x1000;
static volatile DWORD s_wpn_rain_until;
static double s_wpn_tick_ms;
static float s_wpn_seed = 3.7f;
static ID3D11Buffer *s_cb_wpn;
static ID3D11Texture2D *s_env_tex;
static ID3D11ShaderResourceView *s_env_srv;
static ID3D11RenderTargetView *s_env_rtv;
static ID3D11SamplerState *s_env_smp;
static int s_env_state;                         /* 0 not made yet, 1 ready, -1 failed */
static int s_env_have;                          /* a real frame has been copied into it */
static ID3D11Texture2D *s_env_stg;              /* the 8x4 level of the environment copy, read back (the light's direction is found from it) */
static int s_env_stg_pending;
static ID3D11Texture2D *s_env_stg2;             /* 128x72, read asynchronously */
static int s_env_stg2_pending;
static WrView s_wr_pending;
static WrHistory s_wr_history;
static WrScene s_wr_scene;
/* Called on the render thread with the same world-space eye as the flakes. */
float winter_map_heat(const float eye[3]){
    float heat=0;
    for(int i=0;i<s_wr_scene.count;i++){
        const WrPoint *p=s_wr_scene.points+i;
        if(!p->fire || p->gain<=0) continue;
        float d2=wr_travel2(eye,p->pos);
        if(d2<64){
            float t=fminf(1,(8-sqrtf(d2))*.25f);
            heat=fmaxf(heat,t*t*(3-2*t));
        }
    }
    return heat;
}
static WrSpot s_wr_spots[WR_MAX_POINTS];
static volatile LONG s_wr_level_event;
static int s_wr_mission;
/* Renderer publishes nearby emitters. Only the game thread calls the
 * collision engine. No lock is held during a guest physics call. */
typedef struct { int slot; float to[3]; } LampRay;
static SRWLOCK s_lamp_lock=SRWLOCK_INIT;
static struct {
    unsigned generation;
    int mission, count, cursor;
    float eye[3];
    DWORD published;
    LampRay rays[WR_MAX_POINTS];
    struct { DWORD stamp; float eye[3]; int clear; } result[WR_MAX_POINTS];
} s_lamps;
static float s_lamp_vis[WR_MAX_POINTS];
static double s_lamp_time;
void nv2a_gpu_lamp_probe(const char *name,float (*cast)(const float *,const float *))
{
    if(!s_wpn_level) return;
    int mission=wr_mission_id(name);
    if(mission<=0) return;
    DWORD now=GetTickCount();
    LampRay work[4];
    float eye[3];
    int n=0;
    AcquireSRWLockExclusive(&s_lamp_lock);
    unsigned generation=s_lamps.generation;
    if(mission==s_lamps.mission && now-s_lamps.published<150) {
        memcpy(eye,s_lamps.eye,sizeof eye);
        for(int j=0;j<s_lamps.count && n<4;j++){
            if(s_lamps.cursor>=s_lamps.count) s_lamps.cursor=0;
            LampRay *ray=&s_lamps.rays[s_lamps.cursor++];
            int k=ray->slot;
            if(s_lamps.result[k].stamp && now-s_lamps.result[k].stamp<16 &&
               wr_travel2(eye,s_lamps.result[k].eye)<.0036f) continue;
            work[n++]=*ray;
        }
    }
    ReleaseSRWLockExclusive(&s_lamp_lock);
    for(int j=0;j<n;j++) {
        int k=work[j].slot;
        float d=sqrtf(wr_travel2(eye,work[j].to));
        int clear=d<.08f || wr_clear_path(cast(eye,work[j].to),d);
        AcquireSRWLockExclusive(&s_lamp_lock);
        if(s_lamps.generation==generation) {
            s_lamps.result[k].clear=clear;
            s_lamps.result[k].stamp=now;
            memcpy(s_lamps.result[k].eye,eye,sizeof eye);
        }
        ReleaseSRWLockExclusive(&s_lamp_lock);
    }
}
static int wr_lamp_update(double seconds)
{
    DWORD now=GetTickCount();
    float dt=fminf(.1f,(float)(seconds-s_lamp_time));
    s_lamp_time=seconds;
    int blocked=0;
    AcquireSRWLockExclusive(&s_lamp_lock);
    s_lamps.mission=s_wr_mission;
    s_lamps.published=now;
    s_lamps.count=0;
    memcpy(s_lamps.eye,s_cs_eye,sizeof s_cs_eye);
    s_lamps.eye[2]-=.22f;
    for(int i=0;i<s_wr_scene.count;i++) {
        const WrPoint *p=&s_wr_scene.points[i];
        if(!(wr_travel2(p->pos,s_cs_eye)<p->reach*p->reach) || p->gain<=0) {
            s_lamp_vis[i]=0;
            s_lamps.result[i].stamp=0;
            continue;
        }
        LampRay *ray=&s_lamps.rays[s_lamps.count++];
        ray->slot=i;
        memcpy(ray->to,p->pos,sizeof ray->to);
        if(p->fire) ray->to[2]+=.32f;
        int valid=s_lamps.result[i].stamp && now-s_lamps.result[i].stamp<180 &&
                  wr_travel2(s_lamps.eye,s_lamps.result[i].eye)<.25f;
        int clear=valid && s_lamps.result[i].clear;
        if(valid && !clear) ++blocked;
        s_lamp_vis[i]=wr_visibility_step(s_lamp_vis[i],clear,dt);
    }
    ReleaseSRWLockExclusive(&s_lamp_lock);
    return blocked;
}
static float s_sun_visibility;
static double s_sun_time;
static void wr_sky_sun(AoCB *cb)
{
    LONG pending=s_wr_level_event;
    int id=pending ? (int)pending : s_wr_mission;
    float rgb[3];
    if(wr_sun_profile(id,cb->solar,rgb)>0) {
        cb->solar[3]=rgb[2]<.2f ? 2.f : 1.f;
        cb->p10[1]=0; /* avoid simultaneous night overlays in a dim dawn sky */
    }
}
int nv2a_gpu_sun_direction(const char *name,float *dir)
{
    float rgb[3];
    int id=wr_mission_id(name);
    return g_gpu_sky>0 && (s_wpn_level>0 || fx_enabled()) && wr_sun_profile(id,dir,rgb)>0 ? id : 0;
}
static void wpn_sun_bind(WpnCB *cb)
{
    extern int game_sun_visibility(int);
    if(g_gpu_sky<=0) { s_sun_visibility=0; return; }
    float dir[3];
    float power=wr_sun_profile(s_wr_mission,dir,cb->sunRGB);
    if(power<=0) return;
    if(s_wpn_now_s!=s_sun_time) {
        float dt=(float)(s_wpn_now_s-s_sun_time);
        int open=game_sun_visibility(s_wr_mission);
        if(dt>.25f || dt<0) s_sun_visibility=(float)open;
        else s_sun_visibility=wr_sun_fade(s_sun_visibility,(float)open,dt);
        s_sun_time=s_wpn_now_s;
    }
    if(s_sun_visibility<.002f) return;
    wr_to_view(s_cs_R,dir,cb->sunDir);
    cb->sunDir[3]=power*s_sun_visibility;
    cb->sunRGB[3]=.009f;
}
/* Prototype: reuse the existing depth march, no second geometry pass. */
static void wr_contact_candidates(AoCB *cb)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *e = getenv("RECOMP_LOCAL_CONTACT");
        enabled = !e || atoi(e)!=0;
    }
    if (!enabled || !s_wr_mapped || s_wr_level_event) return;
    int id[3]={-1,-1,-1};
    float dist[3]={24,24,24};
    for(int i=0;i<s_wr_scene.count;i++) {
        const WrSpot *s=&s_wr_spots[i];
        const WrPoint *p=&s_wr_scene.points[i];
        if(p->gain<=0) continue;
        float reach=s->slot==i+1 ? s->reach : p->reach;
        float d=sqrtf(wr_travel2(s_cs_eye,p->pos));
        if(d>=dist[2] || d>reach+12) continue;
        int k=2;
        while(k && d<dist[k-1]) {
            dist[k]=dist[k-1]; id[k]=id[k-1]; --k;
        }
        dist[k]=d; id[k]=i;
    }
    for(int n=0;n<2 && id[n]>=0;n++) {
        const WrSpot *s=&s_wr_spots[id[n]];
        const WrPoint *p=&s_wr_scene.points[id[n]];
        float delta[3];
        for(int k=0;k<3;k++) delta[k]=p->pos[k]+s->offset[k]-s_cs_eye[k];
        float (*v)[4]=cb->cone+3*n;
        int spot=s->slot==id[n]+1;
        float reach=spot?s->reach:p->reach;
        if(p->fire) delta[2]+=.55f;
        wr_to_view(s_cs_R,delta,v[0]); v[0][3]=reach;
        wr_to_view(s_cs_R,s->axis,v[1]); v[1][3]=spot?s->outer:-1;
        v[2][0]=spot?fmaxf(s->inner,s->outer+.000001f):-.5f;
        v[2][1]=(spot?8:1.5f)/reach;
        /* Fade near selection ties, before replacing a candidate. */
        v[2][2]=fminf(1,p->gain*(spot?s->gain:.55f))*fminf(1,dist[2]-dist[n])*
                fminf(1,(reach+12-dist[n])*.5f);
    }
    if(id[0]<0) return;
    extern int game_shadow_feet(float *p);
    float feet[3];
    if(game_shadow_feet(feet) && wr_travel2(feet,s_cs_eye)<16) {
        for(int k=0;k<3;k++) cb->caster[0][k]=feet[k]-s_cs_eye[k];
        cb->caster[0][3]=fminf(1.8f,fmaxf(.75f,-cb->caster[0][2]+.12f));
    }
    if(s_frame-s_cast_frame>1) return;
    float nearest[3]={225,225,225};
    for(unsigned j=0;j<s_cast_count;j++) {
        float d=wr_travel2(s_cast_root[j],s_cs_eye);
        if(d>=nearest[2]) continue;
        int at=2;
        while(at>0 && d<nearest[at-1]) {
            nearest[at]=nearest[at-1];
            memcpy(cb->caster[at+1],cb->caster[at],sizeof cb->caster[0]);
            --at;
        }
        nearest[at]=d;
        for(int k=0;k<3;k++) cb->caster[at+1][k]=s_cast_root[j][k]-s_cs_eye[k];
        cb->caster[at+1][3]=1.65f;
    }
}
void nv2a_gpu_weapon_scene(const char *level)
{
    /* The render thread owns the scene, readbacks and history. */
    LONG mission = wr_mission_id(level);
    InterlockedExchange(&s_wr_level_event,mission);
}
static WrProbe s_wr_probe;
static ID3D11Texture2D *s_wr_cube;
static ID3D11ShaderResourceView *s_wr_srv;
static uint32_t s_env_world_frame;
static float s_wpn_ldir[3] ={ 0.5f, 0.6f, -0.3f }, s_wpn_lcol[3] = { 1.0f, 1.0f, 1.0f }, s_wpn_lint;   /* the light the weapon is lit by (smoothed) */

void nv2a_gpu_weapon_config(int level) { s_wpn_level = level < 0 ? 0 : level > 3 ? 3 : level; }
int  nv2a_gpu_weapon_level(void) { return s_wpn_level; }
void nv2a_gpu_weapon_dirt_config(int kind, int level) { if (kind >= 0 && kind < 3) s_wpn_dirt[kind] = level < 0 ? 0 : level > 3 ? 3 : level; }
int  nv2a_gpu_weapon_dirt_level(int kind) { return kind >= 0 && kind < 3 ? s_wpn_dirt[kind] : 0; }
int  nv2a_gpu_weapon_active(void) { extern volatile float winter_hand,winter_gun,winter_water; return winter_water>.01f || winter_hand>.001f || winter_gun>.001f || s_wpn_level > 0 || s_wpn_dirt[0] > 0 || s_wpn_dirt[1] > 0 || s_wpn_dirt[2] > 0; }
/* RAIN ON SOLDIERS follows the player's Weapon rain setting: the weapon's wetness (s_wpn_wet) is the world's, it rises while it rains and
 * dries after. With Weapon rain on and the wetness above a hair, the executor marks the skinned character draws (pg->chrain) and they run
 * the lean variant; dry or Off: not a single draw is touched. Low 0.6 / Medium 1 / High 1.5 of the wetness, like the weapon's rain. */
static float wpn_amount(int kind);
static float chr_wet(void) { return s_wpn_wet * wpn_amount(2); }
int  nv2a_gpu_chrain_on(void) { return s_wpn_dirt[2] > 0 && chr_wet() > 0.02f; }
int  nv2a_gpu_wet_on(void) { return g_gpu_sky_nomoon != 1 &&s_wpn_dirt[2] > 0 && chr_wet() > 0.02f; }   /* not in the Russian levels (snow, not rain: the ripples there were wrong) */   /* the wet world follows Weapon rain too: darker ground, a sky glaze, ripples (the AO passes carry it; dry or Off: nothing runs) */
void nv2a_gpu_weapon_view(float tan_h, float tan_v)
{
    if (tan_h > 0.05f && tan_h < 4.0f && tan_v > 0.05f && tan_v < 4.0f) {
        s_wpn_tan_h = tan_h;
        s_wpn_tan_v = tan_v;
    }
}
void nv2a_gpu_weapon_get_tan(float *h, float *v) { *h = s_wpn_tan_h; *v = s_wpn_tan_v; }
static float wpn_rnd(void)
{
    s_wpn_rng ^= s_wpn_rng << 13;
    s_wpn_rng ^= s_wpn_rng >> 17;
    s_wpn_rng ^= s_wpn_rng << 5;
    return (float)(s_wpn_rng & 0xFFFFFFu) / 16777216.0f;
}

/* A hit: a new splatter on the gun and hands (random place on the gun's part of the view). A hit right after another one (a bullet
 * and the screen blood of the same hit, a burst) only makes the newest one bigger. 8 at most, the oldest goes first. */
static void wpn_blood_add(float strength, int fresh)
{
    double now = s_wpn_now_s > 0.0 ? s_wpn_now_s : now_ms() * 0.001;
    int i, slot = -1, newest = -1;
    for (i = 0; i < WPN_BLOOD_N; i++) {
        if (!s_wpn_bl[i].used) {
            if (slot < 0 || s_wpn_bl[slot].used)
                slot = i;
        } else {
            if (newest < 0 || s_wpn_bl[i].t0 > s_wpn_bl[newest].t0)
                newest = i;
            if (slot < 0 || (s_wpn_bl[slot].used && s_wpn_bl[i].t0 < s_wpn_bl[slot].t0))
                slot = i;
        }
    }
    if (!fresh && newest >= 0 && now - s_wpn_bl[newest].t0 < 0.5) {
        WpnBlood *b = &s_wpn_bl[newest];
        float s = b->str + 0.2f * strength + 0.08f;
        b->str = s > 1.5f ? 1.5f : s;
        return;
    }
    if (slot < 0)
        return;
    {
        WpnBlood *b = &s_wpn_bl[slot];
        b->used = 0;
        b->t0 = now;
        b->x = 0.15f + 0.70f * wpn_rnd();       /* a place on the textures of the gun and hands (their own uv: the blood sticks to the surface) */
        b->y = 0.15f + 0.70f * wpn_rnd();
        b->size = 0.10f + 0.10f * strength;     /* the setting (Low 0.6 / Normal 1 / High 1.5) scales these when drawn (wpn_bind) */
        b->seed = wpn_rnd() * 10.0f;
        b->str = 0.35f + 0.65f * strength;
        b->used = 1;
    }
}

void nv2a_gpu_weapon_trigger(int kind, float strength)
{
    float v;
    if (s_wpn_dirt[kind == 1 ? 1 : 0] <= 0)     /* the dust and the blood settings are separate */
        return;
    strength = strength < 0.0f ? 0.0f : strength > 1.0f ? 1.0f : strength;
    if (kind == 1) {                            /* an explosion near the player: dust */
        v = s_wpn_dust + 0.35f + 0.40f * strength;
        s_wpn_dust = v > 1.0f ? 1.0f : v;
    } else {                                    /* a hit on the player or near him: blood */
        wpn_blood_add(strength, 0);
    }
}
void nv2a_gpu_weapon_blood_color(float r, float g, float b)
{
    s_wpn_bcol[0] = r < 0.0f ? 0.0f : r > 1.0f ? 1.0f : r;
    s_wpn_bcol[1] = g < 0.0f ? 0.0f : g > 1.0f ? 1.0f : g;
    s_wpn_bcol[2] = b < 0.0f ? 0.0f : b > 1.0f ? 1.0f : b;
}
static volatile float s_wpn_aim;
void nv2a_gpu_weapon_aim(float f)
{
    s_wpn_aim = f;
}
void nv2a_gpu_weapon_offset(float x, float y)
{
    s_wpn_off[0] = x;
    s_wpn_off[1] = y;
}
void nv2a_gpu_weapon_rain(float strength)
{
    if (strength <= 0.0f) {
        s_wpn_rain_until = 0;
        return;
    }
    s_wpn_rain_x1000 = (LONG)((strength > 1.0f ? 1.0f : strength) * 1000.0f);
    s_wpn_rain_until = GetTickCount() + 1500;
}
void nv2a_gpu_weapon_clean(void)
{
    int i;
    s_wpn_dust = s_wpn_wet = s_wpn_hwet = 0.0f;
    s_wpn_rain_until = 0;
    wpn_water_clear();
    for (i = 0; i < WPN_BLOOD_N; i++)
        s_wpn_bl[i].used = 0;
}

/* WATER LENS ON THE GUN: the weapon's wetness (it rises while it rains, dries in about 30 s) drives the gun's own copy of the drop simulation;
 * Weapon rain Low / Medium / High is its level. Called every flip, the simulation only needs a nudge about every 100 ms. */
static void wpn_lens_init(void)
{
    static int done;
    if (!done) {
        const char *e = getenv("RECOMP_WEAPON_LENS");
        done = 1;
        if (e && *e)
            s_wpn_lens = atoi(e) != 0;
    }
}
extern volatile float winter_water;
static void wpn_lens_feed(void)
{
    static DWORD last;
    static int was_on;
    DWORD t = GetTickCount();
    wpn_lens_init();
    if (t - last < 100u)
        return;
    last = t;
    {   /* the gun's drops fall while it rains on the player (the setting Low / Medium / High is the level) and drain while it dries; how many land follows how wet the gun already is */
        int raining = (int)(s_wpn_rain_until - t) > 0 && s_wpn_dirt[2] > 0;
        if (raining || winter_water>.015f) {
            float st = raining?(float)s_wpn_rain_x1000 * 0.001f * (0.25f + 0.75f * s_wpn_wet):0;
            wpn_water_rain(fmaxf(st,winter_water), raining?s_wpn_dirt[2]:2);
            was_on = 1;
        } else if (was_on) {
            wpn_water_rain(0.0f, 0);
            was_on = 0;
        }
    }
}
void nv2a_gpu_weapon_lens_set(int on) { s_wpn_lens = on ? 1 : 0; if (!on) wpn_water_clear(); }
int  nv2a_gpu_weapon_lens_get(void) { wpn_lens_init(); return s_wpn_lens; }

/* Once a frame (the flip): the amounts follow time. Rain wets the weapon in about 5 s and it dries in about 30; dust fades in 50 s,
 * blood in 80 s. */
static void wpn_tick(void)
{
    double now = now_ms();
    float dt = s_wpn_tick_ms > 0.0 ? (float)((now - s_wpn_tick_ms) * 0.001) : 0.0f, w;
    static int force = -1;
    int i;
    nv2a_gpu_weapon_frame_end();
    g_nv_wpn_pass = 0;
    {   extern volatile int g_nv_coop_hud;      /* co-op split HUD marker (nv2a_pb_exec.c): a lost end marker ends at the flip */
        g_nv_coop_hud = 0; }
    s_wpn_tick_ms = now;
    s_wpn_now_s = now * 0.001;
    for (i = 0; i < WPN_BLOOD_N; i++)           /* old splatters are gone (the shader fades them out by 190 s) */
        if (s_wpn_bl[i].used && s_wpn_now_s - s_wpn_bl[i].t0 > 195.0)
            s_wpn_bl[i].used = 0;
    if (force < 0) {                            /* RECOMP_WPN_FORCE=1: dust and rain drops always on, a new splatter every 7 s (to judge the look) */
        const char *e = getenv("RECOMP_WPN_FORCE");
        force = e && e[0] == '1';
    }
    if (force) {
        double newest = -1e9;
        s_wpn_dust = 0.9f;
        s_wpn_wet = s_wpn_hwet = 1.0f;
        for (i = 0; i < WPN_BLOOD_N; i++)
            if (s_wpn_bl[i].used && s_wpn_bl[i].t0 > newest)
                newest = s_wpn_bl[i].t0;
        if (s_wpn_dirt[0] > 0 && s_wpn_now_s - newest > 7.0)
            nv2a_gpu_weapon_trigger(0, 0.7f);
        s_wpn_rain_x1000 = 1000;
        s_wpn_rain_until = GetTickCount() + 1500;
        wpn_lens_feed();
        return;
    }
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.25f) dt = 0.25f;
    if ((int)(s_wpn_rain_until - GetTickCount()) > 0)
        w = s_wpn_wet + dt * 0.2f * (float)s_wpn_rain_x1000 * 0.001f;
    else
        w = s_wpn_wet - dt * 0.035f;
    s_wpn_wet = w < 0.0f ? 0.0f : w > 1.0f ? 1.0f : w;
    if ((int)(s_wpn_rain_until - GetTickCount()) > 0)           /* the hands: skin and cloth take about 25 s to soak, and about 80 s to dry */
        w = s_wpn_hwet + dt * 0.045f * (float)s_wpn_rain_x1000 * 0.001f;
    else
        w = s_wpn_hwet - dt * 0.012f;
    s_wpn_hwet = w < 0.0f ? 0.0f : w > 1.0f ? 1.0f : w;
    w = s_wpn_dust - dt * 0.02f;
    s_wpn_dust = w < 0.0f ? 0.0f : w;
    wpn_lens_feed();
}

/* how much the setting of one kind (0 blood, 1 dust, 2 rain) means: Low 0.6, Medium 1, High 1.5 */
static float wpn_amount(int kind)
{
    int l = s_wpn_dirt[kind];
    return l <= 0 ? 0.0f : l == 1 ? 0.6f : l == 2 ? 1.0f : 1.5f;
}

static int wpn_env_make(void)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_SAMPLER_DESC sd;
    if (s_env_state)
        return s_env_state > 0;
    s_env_state = -1;
    memset(&td, 0, sizeof td);
    td.Width = ENV_W;
    td.Height = ENV_H;
    td.MipLevels = 0;                           /* the whole chain */
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_env_tex))
        || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_env_tex, NULL, &s_env_srv))
        || FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_env_tex, NULL, &s_env_rtv)))
        return 0;
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &s_env_smp)))
        return 0;
    td.Width = 8;                               /* level 5 of 256x144 */
    td.Height = 4;
    td.MipLevels = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.MiscFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_env_stg)))
        s_env_stg = NULL;                       /* no light direction then: the weapon keeps the default */
    td.Width = WR_W;                            /* level 1 of 256x144 */
    td.Height = WR_H;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_env_stg2)))
        s_env_stg2 = NULL;                      /* no lamps then */
    s_env_state = 1;
    return 1;
}

/* Before a weapon draw: the constants of the effect and the environment copy bound to t4 / s4 / b5. */
static WpnCB s_wpn_cb_last;                     /* what the constant buffer holds now (both the weapon and the soldier draws write it) */
static int s_wpn_cb_have;
static int wpn_cb_ready(void)
{
    if (!s_cb_wpn) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = sizeof(WpnCB);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_cb_wpn)))
            return 0;
    }
    return 1;
}
static void wpn_cb_put(const WpnCB *cb)
{
    if (!s_wpn_cb_have || memcmp(cb, &s_wpn_cb_last, sizeof *cb)) {
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_cb_wpn, 0, NULL, cb, 0, 0);
        s_wpn_cb_last = *cb;
        s_wpn_cb_have = 1;
    }
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 5, 1, &s_cb_wpn);
}

/* Before a soldier draw (the lean rain variant): only the clock, the wetness and the uv scale; everything else stays zero (no light, no blood). */
static void wpn_bind_chrain(void)
{
    WpnCB cb;
    static float scale = -1.0f;
    if (scale < 0.0f) {                         /* RECOMP_CHR_RAIN_SCALE: how many times the weapon's drop pattern is stretched over a soldier's atlas (the atlas holds the whole body) */
        const char *e = getenv("RECOMP_CHR_RAIN_SCALE");
        scale = e ? (float)atof(e) : 4.0f;
        if (!(scale >= 0.5f && scale <= 40.0f))
            scale = 4.0f;
    }
    if (!wpn_cb_ready())
        return;
    memset(&cb, 0, sizeof cb);
    cb.wp0[3] = (float)fmod(s_wpn_now_s, 10000.0);
    cb.wp1[2] = chr_wet();
    cb.wp4[1] = scale;
    wpn_cb_put(&cb);
}

/* The gun's drops: the newest map of the second simulation (weapon_water.c, one wrapping square tile of the gun's own surface) is uploaded once a frame
 * and bound to t9 / s9 (wrapping sampler) for every weapon draw. Nothing there (the simulation never ran, or Classic style): the slot is cleared. */
static ID3D11SamplerState *s_ww_smp;
static uint32_t s_ww_frame = 0xFFFFFFFFu;
static int s_ww_ok;
static void wpn_tile_bind(void)
{
    ID3D11ShaderResourceView *none = NULL;
    if (s_wpn_lens && s_ww_frame != s_frame) {
        const uint8_t *map;
        int mw = 0, mh = 0;
        uint32_t seq = 0;
        s_ww_frame = s_frame;
        s_ww_ok = 0;
        map = wpn_water_acquire(&mw, &mh, &seq);
        if (map) {
            s_ww_ok = lw_upload(&s_ww_tex, &s_ww_srv, &s_ww_w, &s_ww_h, &s_ww_seq, map, mw, mh, seq);
            wpn_water_release();
        }
    }
    if (!s_ww_smp) {
        D3D11_SAMPLER_DESC sd;
        memset(&sd, 0, sizeof sd);
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &sd, &s_ww_smp)))
            s_ww_smp = NULL;
    }
    if (s_wpn_lens && s_ww_ok && s_ww_srv && s_ww_smp) {
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 9, 1, &s_ww_srv);
        ID3D11DeviceContext_PSSetSamplers(s_ctx, 9, 1, &s_ww_smp);
    } else
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 9, 1, &none);
}

static SRWLOCK s_flash_lock=SRWLOCK_INIT;
static WrFlash s_flashes[9]; /* reserve index zero for the player's effect */
void nv2a_gpu_flash_event(const float *origin, int local)
{
    if(!s_wpn_level) return;
    for(int i=0;i<3;i++) if(!(fabsf(origin[i])<100000)) return;
    AcquireSRWLockExclusive(&s_flash_lock);
    int slot=0;
    if(!local) {
        slot=1;
        for(int j=2;j<9;j++) if(s_flashes[j].start<s_flashes[slot].start) slot=j;
    }
    memcpy(s_flashes[slot].pos,origin,sizeof s_flashes[slot].pos);
    s_flashes[slot].local=local;
    s_flashes[slot].start=now_ms();
    ReleaseSRWLockExclusive(&s_flash_lock);
}
static int wpn_flash_bind(WpnCB *cb,int count,int limit)
{
    static uint32_t frame;
    static int n;
    static float v[2][3], power[2];
    static double reported[2];
    if(frame!=s_frame) {
        frame=s_frame;
        WrFlash events[9];
        AcquireSRWLockShared(&s_flash_lock);
        memcpy(events,s_flashes,sizeof events);
        ReleaseSRWLockShared(&s_flash_lock);
        double now=now_ms();
        n=0;
        for(int group=0;group<2;group++){
            float best=.005f;
            int id=-1;
            for(int j=group;j<(group?9:1);j++){
                float view[3];
                float score=wr_flash_sample(&events[j],now,s_cs_eye,s_cs_R,view);
                if(score>best){best=score;id=j;memcpy(v[n],view,sizeof view);}
            }
            if(id<0) continue;
            if(now-reported[group]>2000){
                fprintf(stderr,"[FLASH] %s reflection, power %.2f\n",group?"NPC":"player",best);
                reported[group]=now;
            }
            power[n++]=best;
        }
    }
    for(int i=0;i<n;i++){
        int k=count;
        if(count==limit){
            k=0;
            for(int j=1;j<count;j++) if(cb->ws2[j][3]<cb->ws2[k][3]) k=j;
            if(power[i]<=cb->ws2[k][3]) continue;
        } else count++;
        memcpy(cb->ws2[k],v[i],sizeof v[i]);
        cb->ws2[k][3]=power[i];
        cb->ws3[k][0]=1; cb->ws3[k][1]=.54f; cb->ws3[k][2]=.16f; cb->ws3[k][3]=.115f;
    }
    return count;
}
static void wpn_bind(const GpuSurf *s, const Nv2aGpuProgram *pg)
{
    WpnCB cb;
    int i;
    s_wpn_draw_frame = s_frame;
    if (!wpn_cb_ready())
        return;
    wpn_env_make();
    memset(&cb, 0, sizeof cb);
    cb.wp0[0] = 0; /* previous screen-wide directional effect stays disabled */
    int worldGun = !g_nv_wpn_pass && pg && pg->weapon && !pg->hand;
    cb.wp0[1] = worldGun ? s_plx_tan_h : s_wpn_tan_h;
    cb.wp0[2] = worldGun ? s_plx_tan_v : s_wpn_tan_v;
    cb.wp0[3] = (float)fmod(s_wpn_now_s, 10000.0);
    {extern volatile float winter_gun,winter_hand,winter_gun_rate,winter_hand_rate;
     cb.wp4[1]=s_wpn_hand_draw?winter_hand_rate:winter_gun_rate;
     cb.wp5[3]=s_wpn_hand_draw?winter_hand:winter_gun;}
    cb.wp1[1] = s_wpn_aim;
    cb.wp1[0] = s_wpn_dust * wpn_amount(1);   /* each setting is how much of its own: dust, */
    cb.wp1[2] = (s_wpn_hand_draw ? s_wpn_hwet : s_wpn_wet) * wpn_amount(2);    /* rain drops (the hands have their own, slower wetness), */
    if(!s_wpn_hand_draw)cb.wp1[2]=fmaxf(cb.wp1[2],winter_water);
    cb.wl0[0] = s_wpn_ldir[0];
    cb.wl0[1] = s_wpn_ldir[1];
    cb.wl0[2] = s_wpn_ldir[2];
    cb.wl0[3] = s_wpn_lint;
    cb.wl1[0] = s_wpn_lcol[0];
    cb.wl1[1] = s_wpn_lcol[1];
    cb.wl1[2] = s_wpn_lcol[2];
    cb.wp1[3] = s_env_have ? 1.0f : 0.0f;
    cb.wp4[0] = s_wpn_hand_draw ? 0.0f : 1.0f;
    cb.wp4[2] = s_wpn_lens ? 1.0f : 0.0f;
    cb.wp4[3] = s_wpn_lens ? 1.0f : 0.0f;    /* the drops come from the simulation (below); Classic keeps the painted beads and runners */
    cb.wp5[0] = wpn_water_look(0);
    cb.wp5[1] = wpn_water_look(1);
    cb.wp5[2] = wpn_water_bend_scale();
    if (s_wpn_level > 0 && !s_wpn_hand_draw) {
        static float gain = -1.0f;
        int lv = s_wpn_level;
        int count = 0;
        if (gain < 0.0f) {                      /* RECOMP_WPN_SHINE_GAIN: how strong the gun's highlight is next to the ground's (1 = the same numbers) */
            const char *e = getenv("RECOMP_WPN_SHINE_GAIN");
            gain = e ? (float)atof(e) : 1.0f;
            if (!(gain >= 0.0f && gain <= 10.0f))
                gain = 1.0f;
        }
        const PbrEnt *mat = pbr_get(pg->plx_hash, pg->plx_phash);
        if (mat && mat->m) {
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 6, 1, &mat->m);
            cb.ws0[0] = (float)mat->rough;
            cb.ws0[1] = (float)mat->metal;
        }
        for (i = 0; i < 3; ++i)
            memcpy(cb.wrR[i], s_cs_R[i], 3*sizeof(float));
        if (!s_wr_mapped && s_wr_srv && s_wr_probe.time > 0 && s_wpn_now_s - s_wr_probe.time < 0.45 && wr_travel2(s_cs_eye, s_wr_probe.eye) < 4.0f) {
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 10, 1, &s_wr_srv);
            cb.ws0[2] = 1.0f;
        }
        cb.ws1[0] = lv == 1 ? 0.09f : lv == 2 ? 0.04f : 0.0f;
        cb.ws1[1] = (lv == 1 ? 0.7f : lv == 2 ? 1.0f : 1.4f) * gain;
        weapon_steel_finish(pg,cb.ws0,cb.ws1,&cb.wp3[3]);
        if (pg->plx_hash==MOSIN_V4) {
            cb.mosin[0]=g_mosin_height*.01f;
            cb.mosin[1]=g_mosin_ao*.01f;
            cb.mosin[2]=mat && mat->rough && mat->metal ? 1.f : 0.f;
            cb.mosin[3]=1.f;
        }
        if (s_wpn_now_s - s_wr_history.time < 0.3 && wr_travel2(s_cs_eye, s_wr_history.eye) < 4.0f)
            for (int li = 0; li < wr_limit(lv); ++li) {
                const WrLight *l = &s_wr_history.lights[li];
                if (l->power <= 0.005f) continue;
                int out = count++;
                wr_to_view(s_cs_R, l->dir, cb.ws2[out]);
                for (i = 0; i < 3; ++i) cb.ws2[out][i] *= l->range;
                cb.ws2[out][3] = l->power;
                for (i = 0; i < 3; ++i) cb.ws3[out][i] = l->col[i]*l->col[i];
                cb.ws3[out][3] = l->radius*l->range;
            }
        cb.ws1[3] = (float)wpn_flash_bind(&cb,count,wr_limit(lv));
        wpn_sun_bind(&cb);
        {
            static int dbg = -1;
            if (dbg < 0) { const char *e = getenv("RECOMP_WPN_SHINE_DEBUG"); dbg = e && e[0] == '1'; }
            cb.ws1[2] = dbg ? 1.0f : 0.0f;
        }
    }
    cb.wp2[0] = s_wpn_bcol[0] * 0.65f;          /* blood colour */
    cb.wp2[1] = s_wpn_bcol[1] * 0.65f;
    cb.wp2[2] = s_wpn_bcol[2] * 0.65f;
    cb.wp2[3] = s_wpn_seed;
    cb.wp3[0] = (float)SC_W(s->d.width);
    cb.wp3[1] = (float)SC_H(s->d.height);
    cb.wp3[2] = worldGun ? 1.0f : 0.0f;
    for (i = 0; i < WPN_BLOOD_N; i++) {
        const WpnBlood *b = &s_wpn_bl[i];
        float age = (float)(s_wpn_now_s - b->t0);
        cb.bl[i][3] = -1.0f;
        if (b->used && age >= 0.0f && age < 195.0f) {
            cb.bl[i][0] = b->x;
            cb.bl[i][1] = b->y;
            float lv = wpn_amount(0);         /* and blood: applied here, so changing it changes the old splatters too */
            float st = b->str * lv;
            cb.bl[i][2] = b->size * (0.55f + 0.45f * lv);
            cb.bl[i][3] = age;
            cb.bs[i][0] = b->seed;
            cb.bs[i][1] = st > 3.0f ? 3.0f : st;
        }
    }
    wpn_cb_put(&cb);
    if (s_env_srv) {
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 4, 1, &s_env_srv);
        ID3D11DeviceContext_PSSetSamplers(s_ctx, 4, 1, &s_env_smp);
    }
    wpn_tile_bind();
}

/* The light the weapon is lit by, found from the picture: the 8x4 level of the environment copy is read back (the copy asked for at the
 * last capture, so the CPU never waits), the bright places are weighted by brightness cubed: their centre says where the light is
 * (screen x -> left / right, screen y -> up / down; a bit of up is added, lights are mostly overhead), their colour is its colour,
 * their contrast with the rest is how directional it is (a grey, even picture gives a weak light). Smoothed over ~0.3 s. */
#include "light_effects.inl"
static void wpn_light_update(void)
{
    D3D11_MAPPED_SUBRESOURCE m;
    if (!s_env_stg)
        return;
    if (s_env_stg_pending && SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_env_stg, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m))) {
        float sw = 0.0f, cx = 0.0f, cy = 0.0f, cr = 0.0f, cg = 0.0f, cb = 0.0f, mean = 0.0f, mx = 0.0f;
        int hot_pixels=0;
        int x, y;
        for (y = 0; y < 4; y++) {
            const unsigned char *row = (const unsigned char *)m.pData + (size_t)y * m.RowPitch;
            for (x = 0; x < 8; x++) {
                float r = row[x * 4 + 0] / 255.0f, g = row[x * 4 + 1] / 255.0f, b = row[x * 4 + 2] / 255.0f;
                float l = 0.299f * r + 0.587f * g + 0.114f * b, w = l * l * l + 1e-4f;
                if (y == 3)
                    w *= 0.1f;                  /* the bottom row holds the gun, the hands and the HUD: they must not light themselves */
                sw += w;
                cx += w * ((float)x + 0.5f) / 8.0f;
                cy += w * ((float)y + 0.5f) / 4.0f;
                cr += w * r; cg += w * g; cb += w * b;
                if((x==3 || x==4) && (y==1 || y==2) && r>.57f &&
                   r-g>.19f && g>.15f && g-b>.08f) hot_pixels++;
                mean += l;
                if (l > mx) mx = l;
            }
        }
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_env_stg, 0);
        if(hot_pixels>=2) fx_flame_tick=GetTickCount();
        s_env_stg_pending = 0;
        if (sw > 0.0f) {
            float lx, ly, lz = -0.3f, ln, cm, contrast, inten, a = 0.12f, nd[3], nc[3];
            cx /= sw; cy /= sw; cr /= sw; cg /= sw; cb /= sw;
            mean /= 32.0f;
            lx = (cx - 0.5f) * 2.4f;
            ly = -(cy - 0.5f) * 2.0f + 0.3f;
            ln = sqrtf(lx * lx + ly * ly + lz * lz);
            nd[0] = lx / ln; nd[1] = ly / ln; nd[2] = lz / ln;
            cm = cr > cg ? (cr > cb ? cr : cb) : (cg > cb ? cg : cb);
            cm = cm > 1e-4f ? cm : 1e-4f;
            nc[0] = 0.45f + 0.55f * cr / cm;    /* the light's colour, pulled towards white */
            nc[1] = 0.45f + 0.55f * cg / cm;
            nc[2] = 0.45f + 0.55f * cb / cm;
            contrast = mx / (mean + 0.05f);
            {   /* how one-sided the picture is (the bright part away from the middle) counts most, contrast a little */
                float off = sqrtf((cx - 0.5f) * (cx - 0.5f) + (cy - 0.5f) * (cy - 0.5f)) * 3.5f;
                float con = (contrast - 1.0f) / 2.5f;
                off = off > 1.0f ? 1.0f : off;
                con = con < 0.0f ? 0.0f : con > 1.0f ? 1.0f : con;
                inten = 0.65f * off + 0.35f * con;
            }
            inten *= mx * 1.6f > 1.0f ? 1.0f : mx * 1.6f;
            s_wpn_ldir[0] += a * (nd[0] - s_wpn_ldir[0]);
            s_wpn_ldir[1] += a * (nd[1] - s_wpn_ldir[1]);
            s_wpn_ldir[2] += a * (nd[2] - s_wpn_ldir[2]);
            s_wpn_lcol[0] += a * (nc[0] - s_wpn_lcol[0]);
            s_wpn_lcol[1] += a * (nc[1] - s_wpn_lcol[1]);
            s_wpn_lcol[2] += a * (nc[2] - s_wpn_lcol[2]);
            s_wpn_lint += a * (inten - s_wpn_lint);
        }
    }
    if (!s_env_stg_pending) {
        ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)s_env_stg, 0, 0, 0, 0, (ID3D11Resource *)s_env_tex, 5, NULL);
        s_env_stg_pending = 1;
    }
}

/* The small world-space cube only needs an update at ~10 Hz. Reuse the same
 * nonblocking readback as the lamp detector. No extra scene passes. */
static void wpn_probe(const WrView *view, const D3D11_MAPPED_SUBRESOURCE *m)
{
    static int failed;
    if (failed || !view->world || view->time-s_wr_probe.time < 0.095) return;
    if (!s_wr_cube) {
        D3D11_TEXTURE2D_DESC td = {0};
        td.Width = td.Height = WR_FACE;
        td.MipLevels = 5;
        td.ArraySize = 6;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_wr_cube)) ||
            FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_wr_cube, NULL, &s_wr_srv))) {
            if (s_wr_cube) ID3D11Texture2D_Release(s_wr_cube);
            s_wr_cube = NULL;
            failed = 1;
            fprintf(stderr, "[WPNSHINE] cube unavailable, direct lights only\n");
            return;
        }
    }
    wr_probe_update(&s_wr_probe, view, (const uint8_t *)m->pData, (int)m->RowPitch);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 10, 1, &none);
    for (int face = 0; face < 6; ++face)
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_wr_cube, face*5, NULL,
                                               s_wr_probe.face[face], WR_FACE*4, 0);
    ID3D11DeviceContext_GenerateMips(s_ctx, s_wr_srv);
}

static void wpn_lamp_update(int world)
{
    D3D11_MAPPED_SUBRESOURCE m;
    if (!s_env_stg2) return;
    if (s_env_stg2_pending) {
        if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_env_stg2, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)))
            return;
        if (s_wpn_now_s - s_wr_pending.time < 0.2) {
            static unsigned reads, lights, clean;
            static double last;
            WrLight peaks[WR_PEAKS];
            int n = wr_find(&s_wr_pending, (const uint8_t *)m.pData, (int)m.RowPitch, peaks);
            wr_track(&s_wr_history, &s_wr_pending, peaks, n);
            wpn_probe(&s_wr_pending, &m);
            ++reads;
            lights += n;
            clean += s_wr_pending.world;
            if (s_wpn_now_s-last >= 5.0) {
                int limit = wr_limit(s_wr_pending.level), active = 0;
                for (int j=0; j<limit; ++j)
                    active += s_wr_history.lights[j].power > 0.005f;
                fprintf(stderr, "[WPNSHINE] GGX54: %u reads, %u depth captures, %u near peaks, %d/%d active, cube %s\n",
                        reads, clean, lights, active, limit, s_wr_srv ? "on" : "off");
                reads = lights = clean = 0;
                last = s_wpn_now_s;
            }
        }
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_env_stg2, 0);
    }
    memcpy(s_wr_pending.r, s_cs_R, sizeof s_cs_R);
    memcpy(s_wr_pending.eye, s_cs_eye, sizeof s_cs_eye);
    s_wr_pending.th = s_plx_tan_h;
    s_wr_pending.tv = s_plx_tan_v;
    s_wr_pending.world = world;
    s_wr_pending.level = s_wpn_level;
    s_wr_pending.time = s_wpn_now_s;
    ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)s_env_stg2, 0, 0, 0, 0, (ID3D11Resource *)s_env_tex, 1, NULL);
    s_env_stg2_pending = 1;
}

static float s_env_uv[4] = { 1.0f, 1.0f, 0.0f, 0.0f };

/* Capture at the first actual weapon draw, before draw state is set up. This
 * includes late particles even if AO ran earlier or skipped the frame. */
static void wpn_before_draw(GpuSurf *s)
{
    static uint32_t attempted;
    static double last;
    LONG event = InterlockedExchange(&s_wr_level_event,0);
    if (event) {
        memset(&s_wr_history,0,sizeof s_wr_history);
        memset(&s_wr_probe,0,sizeof s_wr_probe);
        s_env_stg2_pending = 0;
        s_wr_mapped = 0;
        s_env_world_frame = 0;
        attempted = s_frame-1;
        s_wr_mission=(int)event;
        AcquireSRWLockExclusive(&s_lamp_lock);
        ++s_lamps.generation;
        s_lamps.count=s_lamps.cursor=s_lamps.mission=0;
        memset(s_lamps.result,0,sizeof s_lamps.result);
        ReleaseSRWLockExclusive(&s_lamp_lock);
        memset(s_lamp_vis,0,sizeof s_lamp_vis);
        s_lamp_time=0;
        s_sun_time=0;
        s_sun_visibility=0;
        if (event > 0) {
            char path[64];
            snprintf(path,sizeof path,"mods\\maps\\1_%d.lights",s_wr_mission);
            FILE *file = fopen(path,"r");
            s_wr_mapped = wr_load_scene(&s_wr_scene,file);
            if (file) fclose(file);
            snprintf(path,sizeof path,"mods\\maps\\1_%d.spot",s_wr_mission);
            file = fopen(path,"r");
            int spotCount = wr_load_spots(&s_wr_scene,file,s_wr_spots);
            if (file) fclose(file);
            int fires=0;
            for(int j=0;j<s_wr_scene.count;j++) fires+=s_wr_scene.points[j].fire;
            fprintf(stderr,"[WPNSHINE] GGX75 1_%d loaded %d spots, %d fires, contact quality %d\n",s_wr_mission,spotCount,fires,g_gpu_cs);
            fprintf(stderr,"[WPN] 1_%d.lights: %d points, %s\n",s_wr_mission,s_wr_scene.count,
                    s_wr_mapped ? "world lighting" : "missing or invalid, using screen detection");
        }
    }
    if (s_wr_mapped) {
        if (attempted != s_frame || wr_travel2(s_cs_eye,s_wr_history.eye) > 1e-6f) {
            static double next_report;
            attempted = s_frame;
            int level = s_wpn_level;
            int blocked=wr_lamp_update(s_wpn_now_s);
            int count = wr_visible_lights(&s_wr_history,&s_wr_scene,s_cs_eye,level,s_wpn_now_s,s_wr_spots,s_cs_R,s_lamp_vis);
            if (s_wpn_now_s >= next_report) {
                const WrLight *key = &s_wr_history.lights[0];
                fprintf(stderr,"[WPNSHINE] GGX75 1_%d: %d/%d active, %d blocked, strongest %.2fm power %.3f, camera %.2f %.2f %.2f, sun visibility %.3f\n",
                        s_wr_mission,count,wr_limit(level),blocked,key->range,key->power,s_cs_eye[0],s_cs_eye[1],s_cs_eye[2],s_sun_visibility);
                next_report = s_wpn_now_s + 5.0;
            }
        }
        /* Mapped lighting normally skips the scene copy. Capture the terrain
         * before foreground rendering, independent of lighting updates. */
        if(!ground_snow_on() || s_env_world_frame==s_frame)return;
    }
    if (s_env_world_frame==s_frame || (!s_wr_mapped && attempted == s_frame) || s->d.width < 600 || s->d.height < 400 || s->d.width*10 <= s->d.height*12)
        return;
    attempted = s_frame;
    if (!ground_snow_on() && s_env_world_frame && s_wpn_now_s-last < 0.014) return;
    if (!s->srv && FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s->tex, NULL, &s->srv)))
        return;
    s_wpn_draw_frame = s_frame;
    wpn_env_capture(s->srv, s_env_uv, 1);
    last = s_wpn_now_s;
}


static void wpn_env_capture(ID3D11ShaderResourceView *src, const float *uv, int world)
{
    static unsigned n;
    ID3D11ShaderResourceView *none = NULL;
    D3D11_VIEWPORT vp;
    if ((!nv2a_gpu_weapon_active() && !ground_snow_on()) || s_frame - s_wpn_draw_frame > 90u || !blit_init() || !wpn_env_make())
        return;
    if (!world) {
        memcpy(s_env_uv, uv, sizeof s_env_uv);
        if (s_env_world_frame && s_frame - s_env_world_frame < 4u)   /* prefer the pre-weapon copy over a frame with gun and HUD */
            return;
        if ((n++ % 3u) != 0 && s_env_have)
            return;
    } else {
        s_env_world_frame = s_frame;
    }
    /* Share the world depth captured before the weapon clear. Never infer
     * distance from brightness or reuse the last frame's depth at present. */
    int local = world && !s_wr_mapped && s_wpn_level > 0 && s_env_downsample_ps && s_pd_srv &&
        s_wr_depth_frame == s_frame && s_ao_pframe && s_frame-s_ao_pframe < 30u &&
        s_ao_A > 0.99f && s_ao_B < 0;
    float info[4] = {uv[0], uv[1], s_ao_A, s_ao_B};
    if (world && !local && !s_wr_mapped) {
        static double lastMissing;
        if (s_wpn_now_s-lastMissing > 5.0) {
            fprintf(stderr, "[WPNSHINE] GGX54: skipping frame, depth age %u, projection age %u, sampler %s\n",
                    s_frame-s_wr_depth_frame, s_frame-s_ao_pframe, s_env_downsample_ps ? "ok" : "missing");
            lastMissing = s_wpn_now_s;
        }
    }
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_blit_cb, 0, NULL, info, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_env_rtv, NULL);
    vp.TopLeftX = 0; vp.TopLeftY = 0;
    vp.Width = (float)ENV_W; vp.Height = (float)ENV_H;
    vp.MinDepth = 0; vp.MaxDepth = 1;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
    ID3D11DeviceContext_PSSetShader(s_ctx, local ? s_env_downsample_ps : s_copy_ps, NULL, 0);
    if (local) {
        ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 1, 1, &s_pd_srv);
    }
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &src);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    if (local) ID3D11DeviceContext_PSSetShaderResources(s_ctx, 1, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_GenerateMips(s_ctx, s_env_srv);
    s_env_have = 1;
    wpn_light_update();
    if (local)
        wpn_lamp_update(world);
    bind_forget();
}

static int present_init(HWND hwnd)
{
    IDXGIDevice *xd = NULL;
    IDXGIAdapter *ad = NULL;
    IDXGIFactory2 *fac = NULL;
    DXGI_SWAP_CHAIN_DESC1 sd;
    ID3DBlob *b;
    HRESULT hr;
    const char *e = getenv("RECOMP_GPU_PRESENT");

    if (e && e[0] == '0')
        return 0;
    if (FAILED(ID3D11Device_QueryInterface(s_dev, &IID_IDXGIDevice, (void **)&xd)))
        return 0;
    hr = IDXGIDevice_GetAdapter(xd, &ad);
    IDXGIDevice_Release(xd);
    if (FAILED(hr))
        return 0;
    hr = IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void **)&fac);
    IDXGIAdapter_Release(ad);
    if (FAILED(hr))
        return 0;
    memset(&sd, 0, sizeof sd);
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    /* Three pictures: with two, one is on the screen and the card must wait for the screen to give it back before it can finish the next
     * (measured with a fixed load: 7 ms of work 130 -> 142 fps, 8.5 ms 110 -> 117, and never above the screen's own rate).
     * RECOMP_SWAP_BUFFERS=2 is the old way. */
    {
        const char *n = getenv("RECOMP_SWAP_BUFFERS");
        int v = n ? atoi(n) : 3;
        sd.BufferCount = (UINT)(v < 2 ? 2 : v > 4 ? 4 : v);
    }
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    hr = IDXGIFactory2_CreateSwapChainForHwnd(fac, (IUnknown *)s_dev, hwnd, &sd,
                                              NULL, NULL, &s_sc);
    if (SUCCEEDED(hr))
        IDXGIFactory2_MakeWindowAssociation(fac, hwnd, DXGI_MWA_NO_ALT_ENTER);
    IDXGIFactory2_Release(fac);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] swap chain: 0x%08lX; presenting through"
                        " the window thread\n", (unsigned long)hr);
        s_sc = NULL;
        return 0;
    }
    (void)b;
    if (!blit_init())
        return 0;
    fprintf(stderr, "[NV2A-GPU] presenting from the GPU (swap chain on the"
                    " window; RECOMP_GPU_PRESENT=0 for the old path)\n");
    return 1;
}

/* Hand the window back to GDI (the video overlay is drawn there): a flip
 * swap chain on it would cover whatever GDI draws. */
void nv2a_gpu_present_stop(void)
{
    if (!s_sc)
        return;
    if (s_sc_rtv) {
        ID3D11RenderTargetView_Release(s_sc_rtv);
        s_sc_rtv = NULL;
    }
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    bind_forget();
    ID3D11DeviceContext_Flush(s_ctx);
    IDXGISwapChain1_Release(s_sc);
    s_sc = NULL;
    s_sc_w = s_sc_h = 0;
    s_present_state = -1;
}

/* F12 (fb_present.c sets g_screenshot_request): the picture about to be presented, saved as screenshots\MoH_<date>.png.
 * The back buffer is copied into plain memory here; a worker thread encodes the PNG through GDI+ so the game does not
 * stall for it. The overlays (fps counter, Recomp Settings, the mouse pointer) are separate windows: not in the file. */
extern volatile LONG g_screenshot_request;
volatile LONG g_screenshot_tag;                                 /* > 0: the next picture is named cghost_<tag>_<time>.png */
extern void recomp_osd_show(const char *msg);

typedef struct { uint8_t *px; UINT w, h; wchar_t path[MAX_PATH]; } ShotJob;

static DWORD WINAPI shot_thread(LPVOID p)
{
    ShotJob *j = (ShotJob *)p;
    typedef struct { UINT32 ver; void *cb; BOOL nobg, noext; } GpIn;
    typedef int (WINAPI *startup_fn)(ULONG_PTR *, const GpIn *, void *);
    typedef int (WINAPI *scan0_fn)(INT, INT, INT, INT, BYTE *, void **);
    typedef int (WINAPI *save_fn)(void *, const WCHAR *, const CLSID *, const void *);
    typedef int (WINAPI *disp_fn)(void *);
    static const CLSID png = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    HMODULE gp = LoadLibraryExA("gdiplus.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    int ok = 0;
    if (gp) {
        startup_fn startup = (startup_fn)GetProcAddress(gp, "GdiplusStartup");
        scan0_fn scan0 = (scan0_fn)GetProcAddress(gp, "GdipCreateBitmapFromScan0");
        save_fn save = (save_fn)GetProcAddress(gp, "GdipSaveImageToFile");
        disp_fn dispose = (disp_fn)GetProcAddress(gp, "GdipDisposeImage");
        ULONG_PTR token = 0;
        GpIn in;
        void *bmp = NULL;
        memset(&in, 0, sizeof in);
        in.ver = 1;
        if (startup && scan0 && save && dispose && startup(&token, &in, NULL) == 0) {
            /* 0x22009 = PixelFormat32bppRGB: B, G, R, ignored; the alpha of the swap chain is not used */
            if (scan0((INT)j->w, (INT)j->h, (INT)(j->w * 4), 0x22009, j->px, &bmp) == 0 && bmp) {
                ok = save(bmp, j->path, &png, NULL) == 0;
                dispose(bmp);
            }
        }
    }
    recomp_osd_show(ok ? "Screenshot saved (screenshots folder)" : "Screenshot failed");
    free(j->px);
    free(j);
    return 0;
}

static void shot_take(IDXGISwapChain1 *sc)
{
    ID3D11Texture2D *bb = NULL, *st = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    ShotJob *j;
    SYSTEMTIME t;
    UINT y;
    if (FAILED(IDXGISwapChain1_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb)))
        return;
    ID3D11Texture2D_GetDesc(bb, &d);
    if (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM || !d.Width || !d.Height) {
        ID3D11Texture2D_Release(bb);
        return;
    }
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &st))) {
        ID3D11Texture2D_Release(bb);
        return;
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
    ID3D11Texture2D_Release(bb);
    j = (ShotJob *)calloc(1, sizeof *j);
    if (!j || FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        free(j);
        ID3D11Texture2D_Release(st);
        return;
    }
    j->w = d.Width;
    j->h = d.Height;
    j->px = (uint8_t *)malloc((size_t)d.Width * d.Height * 4);
    if (j->px)
        for (y = 0; y < d.Height; y++)
            memcpy(j->px + (size_t)y * d.Width * 4, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)d.Width * 4);
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)st, 0);
    ID3D11Texture2D_Release(st);
    if (!j->px) {
        free(j);
        return;
    }
    CreateDirectoryW(L"screenshots", NULL);
    GetLocalTime(&t);
    if (g_screenshot_tag > 0)                                   /* the soldier monitor's own pictures (game_patches.c cg_mon_*) */
        swprintf(j->path, MAX_PATH, L"screenshots\\cghost_%03ld_%02u%02u%02u.png", (long)g_screenshot_tag, t.wHour, t.wMinute, t.wSecond);
    else
        swprintf(j->path, MAX_PATH, L"screenshots\\MoH_%04u%02u%02u_%02u%02u%02u_%03u.png", t.wYear, t.wMonth, t.wDay,
                 t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    {
        HANDLE th = CreateThread(NULL, 0, shot_thread, j, 0, NULL);
        if (th)
            CloseHandle(th);
        else {
            free(j->px);
            free(j);
        }
    }
}

/* HUD bar drawn into the presented frame (the stamina bar): an elliptical ring hugging the compass, an arc that drains.
 * The game side calls nv2a_gpu_hud_bar every frame it wants the bar (any thread; lock-free, the values expire after
 * 200 ms); the present thread draws it after the frame, inside the letterboxed picture, so it scales with the picture and
 * is in F12 screenshots. Position and size are fractions of the picture: x, y = top-left, h = height, aspect = width/height.
 * aspect < 0 draws the compass ring style (width/height = -aspect); aspect > 0 the old vertical capsule. */
static volatile LONG s_hb_v[5];         /* x, y, h, aspect, fill, all x 100000 */
static volatile DWORD s_hb_until;
static ID3D11PixelShader *s_hb_ps;
static ID3D11Buffer *s_hb_cb;
static ID3D11BlendState *s_hb_bs;
static int s_hb_state;                  /* 0 not tried, 1 up, -1 failed */

void nv2a_gpu_hud_bar(float x, float y, float h, float aspect, float fill)
{
    if (fill < -1.0f) fill = -1.0f;         /* ring style: a negative fill = idle (greyed), its size is -fill */
    if (fill > 1.0f) fill = 1.0f;
    s_hb_v[0] = (LONG)(x * 100000.0f);
    s_hb_v[1] = (LONG)(y * 100000.0f);
    s_hb_v[2] = (LONG)(h * 100000.0f);
    s_hb_v[3] = (LONG)(aspect * 100000.0f);
    s_hb_v[4] = (LONG)(fill * 100000.0f + (fill < 0.0f ? -0.5f : 0.5f));
    s_hb_until = GetTickCount() + 200;
}

static const char k_hb_hlsl[] =
    "cbuffer P : register(b1) { float4 pb; };\n"        /* bar width, height in pixels, fill 0..1, outline thickness */
    "float4 psbar(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float w = pb.x, h = pb.y, t = abs(pb.w);\n"
    "    if (pb.w >= 0.0) {\n"                                                          /* capsule style: vertical grey capsule, fills from the bottom */
    "        float2 q = uv * float2(w, h);\n"
    "        float rc = w * 0.5;\n"
    "        float dc = length(float2(q.x - rc, q.y - clamp(q.y, rc, h - rc))) - rc;\n"
    "        float cv = saturate(0.5 - dc);\n"
    "        float rg = saturate(dc + t + 0.5);\n"
    "        float fy = pb.z >= 0.999 ? -1.0 : (h - t) - pb.z * (h - 2.0 * t);\n"
    "        float fl = saturate(q.y - fy + 0.5);\n"
    "        float sd = max(rg, fl);\n"
    "        return float4(lerp(float3(0.02, 0.025, 0.02), float3(0.54, 0.545, 0.54), sd), cv * lerp(0.40, 0.96, sd));\n"
    "    }\n"
    "    float2 r = 0.5 * float2(w, h);\n"
    "    float2 e = (uv * float2(w, h) - r) / r;\n"                                   /* -1..1 across the box */
    "    float rho = length(e);\n"
    "    float d = (rho - 1.0) / max(length(e / r) / max(rho, 1e-4), 1e-6);\n"          /* distance to the ellipse edge in pixels, < 0 inside */
    "    float cov = saturate(0.5 - d) * saturate(d + t + 0.5);\n"                      /* a ring t pixels wide */
    "    float deg = degrees(atan2(e.x, -e.y));\n"                                      /* 0 = top, clockwise */
    "    if (deg < 0.0) deg += 360.0;\n"
    "    float rel = deg - 209.0;\n"                                                    /* the arc starts at the compass' lower left (beside the medkit box) ... */
    "    if (rel < 0.0) rel += 360.0;\n"
    "    if (rel > 301.0) discard;\n"                                                   /* ... and ends at its lower right (beside the '1' box); only the part the boxes cover is left out */
    "    float f = abs(pb.z);\n"                                                        /* pb.z < 0 = idle (greyed), > 0 = active */
    "    float solid = (f >= 0.999 || rel <= f * 301.0) ? 1.0 : 0.0;\n"
    "    float3 on = pb.z < 0.0 ? float3(0.80, 0.80, 0.76) : float3(1.0, 0.82, 0.22);\n"
    "    float3 col = lerp(float3(0.02, 0.025, 0.02), on, solid);\n"
    "    return float4(col, cov * lerp(0.45, pb.z < 0.0 ? 0.55 : 0.97, solid));\n"
    "}\n";

static int hud_bar_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_BLEND_DESC bl;
    HRESULT hr;

    if (s_hb_state)
        return s_hb_state > 0;
    s_hb_state = -1;
    hr = fxc_compile(k_hb_hlsl, sizeof k_hb_hlsl - 1, "hud_bar", NULL, NULL, "psbar", "ps_4_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] hud bar: compile failed (0x%08lX)\n%s\n", (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                        ID3D10Blob_GetBufferSize(code), NULL, &s_hb_ps);
    ID3D10Blob_Release(code);
    if (FAILED(hr))
        return 0;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_hb_cb)))
        return 0;
    memset(&bl, 0, sizeof bl);
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_hb_bs)))
        return 0;
    s_hb_state = 1;
    return 1;
}

/* Called inside nv2a_gpu_present right after the frame blit: the render target is bound, the blit's VS / constant
 * buffer / topology are set. frame = the picture's rectangle inside the window. */
static void hud_bar_draw(const D3D11_VIEWPORT *frame)
{
    D3D11_VIEWPORT vp;
    float pb[4], bw, bh;
    int ring;

    if ((int)(s_hb_until - GetTickCount()) <= 0 || !hud_bar_init())
        return;
    ring = s_hb_v[3] < 0;                   /* a negative aspect asks for the compass ring style */
    bh = (float)(int)(frame->Height * (float)s_hb_v[2] * 0.00001f + 0.5f);
    bw = (float)(int)(bh * (float)(ring ? -s_hb_v[3] : s_hb_v[3]) * 0.00001f + 0.5f);
    if (bw < 4.0f || bh < 8.0f)
        return;
    vp.TopLeftX = (float)(int)(frame->TopLeftX + frame->Width * (float)s_hb_v[0] * 0.00001f + 0.5f);
    vp.TopLeftY = (float)(int)(frame->TopLeftY + frame->Height * (float)s_hb_v[1] * 0.00001f + 0.5f);
    vp.Width = bw;
    vp.Height = bh;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    pb[0] = bw;
    pb[1] = bh;
    pb[2] = (float)s_hb_v[4] * 0.00001f;
    if (ring)
        pb[3] = -(bh * 0.0145f > 2.0f ? bh * 0.0145f : 2.0f);   /* negative = ring style, magnitude = thickness (the compass' thin black band, 5 px at 1440p) */
    else
        pb[3] = bw * 0.10f > 1.5f ? bw * 0.10f : 1.5f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_hb_cb, 0, NULL, pb, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_hb_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_hb_cb);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* BLOOD PUFFS (Blood style "3D", mygame blood_puff.c): each puff is one billboard drawn with a pixel shader that makes the
 * shape from animated noise, eroding it as the puff ages (the picture keeps changing and the blood thins out and evaporates).
 * blood_puff_collect gives the live puffs already projected to the picture (far first). One viewport + Draw(3) per puff. */
typedef struct { float x, y, r, age, seed, alpha, kind, dx, dy, stretch, rm, depth; } BloodPuffDraw;
extern int blood_puff_collect(BloodPuffDraw *out, int max, float aspect);
extern void game_blood_stain_rgb(int rgb[3]);
extern int game_blood_style_get(void);
static ID3D11PixelShader *s_pf_ps, *s_gas_ps;
static ID3D11Buffer *s_pf_cb;
static int s_pf_state;

static const char k_pf_hlsl[] =
    "cbuffer P : register(b1) { float4 pa; float4 pc; float4 pd; float4 pe; float4 pf; float4 pg; };\n"   /* pa = age, seed, alpha, kind; pc = blood colour; pd = direction x, y, stretch, side in pixels; pe = frame left, top, depth texels per pixel x, y; pf = depth A, B, puff depth m, puff radius m (<= 0: no depth test); pg = last depth texel x, y */
    "Texture2D<float> zt : register(t1);\n"                                                                    /* the world's depth, copied before the weapon pass */
    "float zfade(float2 pos)\n"
    "{\n"
    "    if (pf.w <= 0.0) return 1.0;\n"
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    float e = zt.Load(int3(int2(t), 0)) - pf.x;\n"
    "    if (e > -1e-7) return 1.0;\n"                                                                              /* nothing drawn there (sky) */
    "    float sw = pf.y / e;\n"                                                                                    /* the surface's view depth */
    "    return saturate((sw - pf.z) / (pf.w * 0.6) + 0.3);\n"                                                      /* a surface behind the centre by 0.4 radius: clear; in front by half a radius: gone */
    "}\n"
    "Texture2D<float> zl : register(t2);\n"                                                                     /* the plane at present time (the weapon pass drew into it) */
    "float zweapon(float2 pos)\n"
    "{\n"
    "    if (pg.z < 0.5 || pf.w <= 0.0 || pf.z < 0.7) return 1.0;\n"                                                 /* no weapon pass this frame, or the puff is at the muzzle */
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    return zl.Load(int3(int2(t), 0)) < 0.99999 ? 0.0 : 1.0;\n"                                                 /* anything drawn after the clear (the gun) is in front of the world: it hides the puff */
    "}\n"
    "float hh(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }\n"
    "float vn(float2 p)\n"
    "{\n"
    "    float2 i = floor(p), f = frac(p);\n"
    "    f = f * f * (3.0 - 2.0 * f);\n"
    "    return lerp(lerp(hh(i), hh(i + float2(1, 0)), f.x), lerp(hh(i + float2(0, 1)), hh(i + float2(1, 1)), f.x), f.y);\n"
    "}\n"
    "float fbm(float2 p)\n"
    "{\n"
    "    float a = 0.5, s = 0.0;\n"
    "    for (int i = 0; i < 4; i++) { s += a * vn(p); p = p * 2.03 + float2(17.3, 9.1); a *= 0.5; }\n"
    "    return s;\n"
    "}\n"
    "float4 pspuff(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float zf = zfade(p.xy) * zweapon(p.xy);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float age = pa.x, seed = pa.y, kind = pa.w, st = pd.z;\n"
    "    bool dust = kind > 3.5, mist = (kind < 1.5 && kind > 0.5) || dust, streak = kind > 1.5 && kind < 2.5, drop = kind > 2.5 && !dust;\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    if (pc.w > 0.5 && kind < 1.5) {\n"                                    /* style 3D smoke: the first, smoky look (soft round clouds), now in the blood's own red. Streaks and drops (kind 2, 3: the severed limbs jets, the hit's fine jets) keep the 3D style's own look */
    "        float2 so = float2(seed * 1.37, seed * 0.71);\n"
    "        float2 sw =float2(fbm(q * 1.6 + so + age * 0.9), fbm(q * 1.6 + so + 7.7 - age * 0.7)) - 0.5;\n"
    "        float2 sq = q + sw * 0.9;\n"
    "        float sf = (1.0 - length(sq)) + (fbm(sq * 2.4 + so + float2(age * 1.3, -age * 0.8)) - 0.5) * 0.9;\n"
    "        float sthr = 0.06 + age * 0.78;\n"
    "        float sd = smoothstep(sthr, sthr + 0.30, sf) * smoothstep(1.0, 0.72, length(q));\n"
    "        float sk = saturate(kind);\n"
    "        float sa = sd * (1.0 - smoothstep(0.50, 1.0, age)) * pa.z * lerp(0.95, 0.55, sk);\n"
    "        float sc = saturate((sf - sthr) * 1.6);\n"
    "        float3 slt = saturate(pc.rgb * 1.45 + float3(0.05, 0.0, 0.0));\n"      /* red all the way: no white / pink mixed in */
    "        return float4(lerp(slt, pc.rgb * 0.55, sc * (1.0 - age * 0.6) * (1.0 - sk * 0.5)), saturate(sa) * zf);\n"
    "    }\n"
    "    float2 dir = pd.xy, perp = float2(-pd.y, pd.x);\n"
    "    float2 qq = float2(dot(q, dir), dot(q, perp) * st);\n"            /* shape space: the long axis along the travel, thin across */
    "    if (streak) qq.y /= lerp(0.40, 1.0, saturate(qq.x * 0.5 + 0.5));\n"  /* a comet: thick head, thin tail */
    "    float2 o = float2(seed * 1.37, seed * 0.71);\n"
    "    float amp = streak ? 0.30 : drop ? 0.18 : mist ? 1.0 : 0.85;\n"
    "    float2 w = float2(fbm(qq * 1.6 + o + age * 0.9), fbm(qq * 1.6 + o + 7.7 - age * 0.7)) - 0.5;\n"   /* a warp that moves: the shape keeps changing */
    "    float2 qw = qq + w * amp;\n"
    "    float r = length(qw);\n"
    "    float n = fbm(qw * 2.6 + o + float2(age * 1.3, -age * 0.8));\n"
    "    float field = (1.0 - r) + (n - 0.5) * (streak ? 0.45 : drop ? 0.25 : mist ? 1.15 : 1.0);\n"
    "    float thr = (mist ? 0.10 : 0.05) + age * (mist ? 0.60 : 0.70);\n"                                     /* it breaks up and dries away */
    "    float soft = mist ? 0.55 : (streak || drop) ? 0.11 : 0.30;\n"                                          /* clouds are soft, streaks and drops keep an edge */
    "    float dens = smoothstep(thr, thr + soft, field);\n"
    "    dens *= smoothstep(1.0, 0.78, length(q));\n"
    "    float fade = 1.0 - smoothstep(0.55, 1.0, age);\n"
    "    float a = dens * fade * pa.z * (dust ? (st > 1.2 ? 0.80 : 0.50) : mist ? 0.58 : streak ? 0.90 : drop ? 0.96 : 0.82);\n"
    "    float2 g = float2(ddx(field), ddy(field)) * pd.w * 0.5;\n"                                            /* the surface slope per unit of the shape: a wet, round look */
    "    float3 nrm = normalize(float3(-g * 0.8, 1.0));\n"
    "    float3 L = normalize(float3(-0.45, 0.55, 0.70));\n"
    "    float diff = saturate(dot(nrm, L));\n"
    "    float spec = pow(saturate(dot(nrm, normalize(L + float3(0, 0, 1)))), 26.0);\n"
    "    float thick = saturate((field - thr) * 2.2);\n"
    "    float3 col = lerp(pc.rgb * 0.75, pc.rgb * 1.45, diff);\n"                                             /* the chosen colour, darker away from the light (the look he liked) */
    "    col = lerp(pc.rgb * 1.15, col, thick);\n"
    "    if (dust) col = lerp(float3(0.66, 0.62, 0.54), float3(0.44, 0.41, 0.36), saturate(n * 1.3)); else if (mist) col = pc.rgb * (0.95 + 0.30 * n);\n"                                                          /* a cloud: the chosen colour, lumpy */
    "    else if (!dust) col += spec * float3(1.0, 0.80, 0.75) * ((streak || drop) ? 0.55 : 0.22) * thick * (1.0 - age * 0.7);\n"   /* a wet highlight, dull as it dries */
    "    col *= lerp(1.0, 0.72, age);\n"                                                                        /* drying: darker, not paler */
    "    return float4(saturate(col), saturate(a) * zf);\n"
    "}\n"
    /* SMOKE GRENADE cloud (mygame smoke.c): a cheaper cousin of the smoke look above, because a cloud is many big puffs and the player may stand in it.
     * One 3-octave noise instead of three 4-octave ones, the corners of the square are thrown away before any noise. pa = age, seed, alpha; pc.rgb = the smoke's colour. */
    "float fbm3(float2 p)\n"
    "{\n"
    "    float a = 0.5, s = 0.0;\n"
    "    for (int i = 0; i < 3; i++) { s += a * vn(p); p = p * 2.03 + float2(17.3, 9.1); a *= 0.5; }\n"
    "    return s;\n"
    "}\n"
    "float4 psgas(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float age = pa.x, seed = pa.y;\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    float rl = length(q);\n"
    "    if (rl > 1.0) discard;\n"
    "    float zf = zfade(p.xy) * zweapon(p.xy);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float2 so = float2(seed * 1.37, seed * 0.71);\n"
    "    float tt = pd.x;\n"                                                                                      /* the animation clock (seconds x 0.6), separate from the slow erosion age */
    "    float2 sw = float2(fbm(q * 1.6 + so + tt * 0.9), fbm(q * 1.6 + so + 7.7 - tt * 0.7)) - 0.5;\n"        /* the blood puffs' 3D smoke look: a warp that keeps moving, so the cloud boils instead of sliding as a picture */
    "    float2 sq = q + sw * 0.9;\n"
    "    float sf = (1.0 - length(sq)) + (fbm(sq * 2.4 + so + float2(tt * 1.3, -tt * 0.8)) - 0.5) * 0.9;\n"
    "    float thr = 0.06 + age * 0.78;\n"                                                                      /* it breaks up and evaporates over its life */
    "    float sd = smoothstep(thr, thr + 0.30, sf) * smoothstep(1.0, 0.72, rl);\n"
    "    float a = sd * (1.0 - smoothstep(0.50, 1.0, age)) * pa.z * 0.95;\n"
    "    float sc = saturate((sf - thr) * 1.6);\n"
    "    float3 slt = saturate(pc.rgb * 1.45);\n"
    "    float3 col = lerp(slt, pc.rgb * 0.55, sc * (1.0 - age * 0.6));\n"
    "    return float4(col, saturate(a) * zf);\n"
    "}\n"
    /* SMOKE GRENADE flipbook (mods\recomp\smoke\flip.bin): a 4x4 sheet of 256x256 frames cut from real smoke footage (white on black, so the picture is the opacity).
     * One texture fetch pair per pixel instead of noise, so standing inside the cloud costs almost nothing. Each puff plays the sheet from its own start frame,
     * turned and mirrored by its seed. pd.x = puff age seconds * 0.6. */
    "Texture2D ft : register(t0);\n"
    "SamplerState fs : register(s0);\n"
    "float4 psflip(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float zf = zfade(p.xy) * zweapon(p.xy);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float age = pa.x, seed = pa.y;\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    float ang = (frac(seed * 7.13) - 0.5) * 1.2;\n"
    "    float cs = cos(ang), sn = sin(ang);\n"
    "    q = float2(cs * q.x - sn * q.y, sn * q.x + cs * q.y);\n"
    "    if (frac(seed * 3.7) > 0.5) q.x = -q.x;\n"
    "    float2 lu = saturate(q * 0.5 + 0.5) * 0.99 + 0.005;\n"
    "    float fr = min(pd.x * 3.3333 + frac(seed * 5.3) * 3.0, 14.99);\n"
    "    float f0 = floor(fr), fm = fr - f0, f1 = min(f0 + 1.0, 15.0);\n"
    "    float2 c0 = float2(fmod(f0, 4.0), floor(f0 / 4.0)), c1 = float2(fmod(f1, 4.0), floor(f1 / 4.0));\n"
    "    float t = lerp(ft.Sample(fs, (c0 + lu) * 0.25).r, ft.Sample(fs, (c1 + lu) * 0.25).r, fm);\n"
    "    float a = saturate(t * 1.1) * (1.0 - smoothstep(0.50, 1.0, age)) * pa.z * zf;\n"
    "    return float4(saturate(pc.rgb * (0.80 + 0.30 * t)), a);\n"
    "}\n"
    /* BLOOD MIST (mygame blood_puff.c, mods\recomp\blood\mist.bin): one cloud = one billboard that plays a clip of the 3 x 3 atlas (each clip 4 x 4 cells of 256 px,
     * R density, G light from above, B / A flow to the next cell, as in the smoke sheet). pa = age 0..1, seed, alpha, kind (4 + clip); pd = the wound's y, the turn, the wound's x + 2.
     * The cells are spread in time as k = 15 * age^(1 / 1.7) (the burst gets most of them); the flow carries each cell toward the next. */
    "float2 mistcell(float2 lc, float fr, float2 base)\n"                                                      /* density and light of the footage at lc (-1..1 over one cell) at cell time fr */
    "{\n"
    "    float2 lu = saturate(lc * 0.5 + 0.5) * 0.99 + 0.005;\n"
    "    float f0 = floor(fr), fm = fr - f0, f1 = min(f0 + 1.0, 15.0);\n"
    "    float2 c0 = base + float2(fmod(f0, 4.0), floor(f0 / 4.0)), c1 = base + float2(fmod(f1, 4.0), floor(f1 / 4.0));\n"
    "    float2 fl = (ft.Sample(fs, (c0 + lu) * 0.0833333).ba * 2.0 - 1.0) * 0.0625;\n"
    "    float4 s0 = ft.Sample(fs, (c0 + clamp(lu - fl * fm, 0.005, 0.995)) * 0.0833333);\n"
    "    float4 s1 = ft.Sample(fs, (c1 + clamp(lu + fl * (1.0 - fm), 0.005, 0.995)) * 0.0833333);\n"
    "    return float2(lerp(s0.r, s1.r, fm), lerp(s0.g, s1.g, fm));\n"
    "}\n"
    /* the mist cloud (kind 4 + clip = a jet, kind 13 + clip = a body on the wound): the footage as it is, mirrored when pd.x < 0 and then turned by pd.y radians,
     * so a jet can leave at ANY angle. blood_puff.c puts the footage's anchor point (the cone's apex / the cloud's centre of mass) on the wound. */
    "float4 psmist(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float zf = zfade(p.xy) * zweapon(p.xy);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float age = saturate(pa.x);\n"
    "    float body = pa.w > 12.5 ? 1.0 : 0.0;\n"
    "    float cl = floor(pa.w - (body > 0.5 ? 12.5 : 3.5));\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    if (pd.x < 0.0) q.x = -q.x;\n"
    "    float ca = cos(pd.y), sna = sin(pd.y);\n"
    "    q = float2(ca * q.x - sna * q.y, sna * q.x + ca * q.y);\n"
    "    float fr = min(15.0 * pow(age, 0.5882353), 14.99);\n"
    "    float2 base = float2(fmod(cl, 3.0), floor(cl / 3.0)) * 4.0;\n"
    "    float2 m = mistcell(q, fr, base);\n"
    "    float a = saturate(m.x * (body > 0.5 ? 0.9 : 1.0)) * (1.0 - smoothstep(0.88, 1.0, age)) * pa.z * zf;\n"
    "    float lit = 0.64 + 0.44 * m.y;\n"                                                                          /* darker than round 7 (1.25 x 0.72..1.22): a deeper red */
    "    return float4(saturate(pc.rgb * 0.92 * (lit * (0.88 + 0.16 * m.x))), a);\n"
    "}\n";

static ID3D11PixelShader *s_flip_ps;
static ID3D11ShaderResourceView *s_flip_srv;
static int s_flip_state;                 /* 0 not tried, 1 up, -1 failed */
extern const unsigned char *smoke_flip_pixels(void);   /* mygame smoke.c: the 1024x1024 R8 sheet, NULL if the file is missing */
static int flip_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    ID3D11Texture2D *tex = NULL;
    D3D11_TEXTURE2D_DESC td;
    const unsigned char *px;
    if (s_flip_state)
        return s_flip_state > 0;
    s_flip_state = -1;
    px = smoke_flip_pixels();
    if (!px || !s_blit_smp)
        return 0;
    if (FAILED(fxc_compile(k_pf_hlsl, sizeof k_pf_hlsl - 1, "smoke_flip", NULL, NULL, "psflip", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] smoke flipbook: compile failed\n%s\n", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_flip_ps))) {
        ID3D10Blob_Release(code);
        s_flip_ps = NULL;
        return 0;
    }
    ID3D10Blob_Release(code);
    memset(&td, 0, sizeof td);
    td.Width = 1024; td.Height = 1024; td.MipLevels = 0; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &tex)))
        return 0;
    if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &s_flip_srv))) {
        ID3D11Texture2D_Release(tex);
        return 0;
    }
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)tex, 0, NULL, px, 1024 * 4, 0);
    ID3D11DeviceContext_GenerateMips(s_ctx, s_flip_srv);
    ID3D11Texture2D_Release(tex);
    s_flip_state = 1;
    return 1;
}

/* SMOKE flipbook, BATCHED: one DrawInstanced for every puff. Per puff two float4 in a structured buffer: (x, y of the centre as fractions of the picture, half side in pixels, age)
 * and (seed, alpha, animation clock, 0). Instances are drawn in order, far first, so the blending order is the same as with one draw per puff. */
static const char k_fi_hlsl[] =
    "cbuffer P : register(b1) { float4 pa; float4 pc; float4 pd; float4 pe; float4 pf; float4 pg; };\n"      /* pe, pf, pg = the depth part, as in the puff shaders; pc.rgb = the smoke's colour, pd.xy = the picture's size in pixels */
    "Texture2D ft : register(t0);\n"
    "Texture2D iceA : register(t4), iceB : register(t5);\n"
    "Texture2D snowScene : register(t6);\n"
    "Texture2D solePhoto : register(t7);\n"
    "StructuredBuffer<float4> inst : register(t3);\n"
    "Texture2D<float> zt : register(t1);\n"
    "Texture2D<float> zl : register(t2);\n"
    "float zdep(float2 pos, float dep, float rad)\n"
    "{\n"
    "    if (rad <= 0.0) return 1.0;\n"
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    float e = zt.Load(int3(int2(t), 0)) - pf.x;\n"
    "    float r = 1.0;\n"
    "    if (e <= -1e-7) r = saturate((pf.y / e - dep) / (rad * 0.6) + 0.3);\n"
    "    if (pg.z > 0.5 && dep >= 0.7 && zl.Load(int3(int2(t), 0)) < 0.99999) r = 0.0;\n"
    "    return r;\n"
    "}\n"
    "SamplerState fs : register(s0);\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; nointerpolation float4 a : TEXCOORD1; nointerpolation float4 b : TEXCOORD2; nointerpolation float4 c : TEXCOORD3; };\n"
    "VO vsfi(uint vid : SV_VertexID, uint iid : SV_InstanceID)\n"
    "{\n"
    "    VO o;\n"
    "    float4 a = inst[iid * 3], b = inst[iid * 3 + 1];\n"
    "    float2 c = float2(vid & 1, vid >> 1);\n"
    "    if((b.w==5 || b.w==6) && pg.z>.5){\n"
    "        float x=b.w==6 ? inst[iid*3+2].z : a.x;\n"
    "        float top=1.1; float2 scale=pd.xy*pe.zw;\n"
    "        [loop] for(int j=0;j<29;j++){\n"
    "            float y=.31+.024*j;\n"
    "            if(zl.Load(int3(int2(float2(x,y)*scale),0))<.99999){ top=y;break; }\n"
    "        }\n"
    "        if(top<1){\n"
    "            [unroll] for(int k=0;k<4;k++){\n"
    "                float y=top-.012*exp2(-float(k));\n"
    "                if(zl.Load(int3(int2(float2(x,y)*scale),0))<.99999) top=y;\n"
    "            }\n"
    "            if(b.w==5 && a.y>top){b.y*=saturate(1-(a.y-top)*6);a.y=top;}\n"
    "            if(b.w==6) a.y+=top-.64;\n"
    "        }\n"
    "    }\n"
    "    float2 sp = (a.xy * pd.xy + (c * 2.0 - 1.0) * a.z) / pd.xy;\n"
    "    if(b.w==3) sp=c;\n"
    "    o.p = float4(sp.x * 2.0 - 1.0, 1.0 - sp.y * 2.0, 0.0, 1.0);\n"
    "    o.uv = c; o.a = a; o.b = b; o.c = inst[iid * 3 + 2];\n"
    "    return o;\n"
    "}\n"
    "float4 psfi(VO i) : SV_Target\n"
    "{\n"
    "    if (i.b.w == 3) {\n"
    "        float2 t = clamp((i.p.xy-pe.xy)*pe.zw,0.0,pg.xy);\n"
    "        float e = zt.Load(int3(int2(t),0))-pf.x;\n"
    "        float d = e < -1e-7 ? pf.y/e : 150.0;\n"
    "        float down=-(i.c.x+(1-2*i.uv.y)*i.c.y);\n"
    "        d=min(d,1.68/max(.009,down));\n"
    "        float model=smoothstep(.02,.16,min(i.uv.x-.17,.83-i.uv.x))*smoothstep(.35,.56,i.uv.y);\n"
    "        float mask=pg.z>.5 && zl.Load(int3(int2(t),0))<.99999 ? model : 0;\n"
    "        float fog = i.b.y*smoothstep(3,12,d)*(1-exp2(-max(0,d-3)*0.028));\n"
    "        fog=lerp(fog,.96*smoothstep(2,15,d),i.c.w);\n"
    "        fog*=1-mask;\n"
    "        float cold=saturate(i.b.x);\n"
    "        float2 uv=i.uv;\n"
    "        float2 v=abs(uv*2-1);\n"
    "        float edge=max(v.x,v.y)+.08*min(v.x,v.y);\n"
    "        float crystal=iceA.SampleLevel(fs,uv,0).a;\n"
    "        float glaze=iceB.SampleLevel(fs,uv,0).a;\n"
    "        float rim=smoothstep(.95-.46*cold,1.08-.16*cold,edge+.11*glaze);\n"
    "        float frost=cold*rim*(.36*crystal+.46*glaze);\n"
    "        float condensation=i.b.z*smoothstep(.73,1.04,edge)*smoothstep(.35,.96,uv.y)*(.6+.4*glaze);\n"
    "        frost+=condensation*(1-frost);\n"
    "        float glare=i.b.w==3 ? i.c.z*smoothstep(.48,.96,uv.y)*smoothstep(1,5,d)*(1-smoothstep(35,90,d)) : 0;\n"
    "        glare*=1-mask;\n"
    "        return float4(lerp(float3(.78,.85,.92),float3(.93,.98,1),crystal*rim),saturate(fog+(1-fog)*frost+glare));\n"
    "    }\n"
    "    float zf = zdep(i.p.xy, i.c.x, i.c.y);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float age = i.a.w, seed = i.b.x;\n"
    "    float2 q = (i.uv - 0.5) * 2.0;\n"
    "    if(i.b.w>0){\n"
    "        if(i.b.w==7){\n"
    "            float2 boot=float2(dot(q,float2(i.b.x,i.b.z)),dot(q,i.c.zw));\n"
    "            float2 uvBoot=float2(.5+.285*boot.y*(age<0?-1:1),.495-.46*boot.x);\n"
    "            float2 sole=float2((uvBoot.x-.495-.22*(uvBoot.y-.5))/.21,(uvBoot.y-.49)/.445);\n"
    "            float width=1-.31*smoothstep(-.24,.38,sole.y)+.07*smoothstep(.4,.75,sole.y);\n"
    "            float2 cap=float2(sole.x/width,max(0,abs(sole.y)-.57)/.43);\n"
    "            float radius=length(cap);\n"
    "            float3 ground=snowScene.SampleLevel(fs,i.p.xy/pd.xy,0).rgb;\n"
    "            float snow=smoothstep(.045,.19,ground.b)*smoothstep(-.09,.01,ground.b-ground.r);\n"
    "            float lod=clamp(log2(210/max(1,i.a.z)),0,4);\n"
    "            float cavity=1-smoothstep(.74,1.01,radius);\n"
    "            float pressure=cavity*i.b.y;\n"
    "            float2 viewShift=float2(i.c.w*.285*(age<0?-1:1),-i.b.z*.46);\n"
    "            float2 displaced=uvBoot+clamp(viewShift,-2,2)*pressure*.025;\n"
    "            float3 photo=solePhoto.SampleLevel(fs,displaced,lod).rgb;\n"
    "            float dent=saturate((.81-photo.r)*3.1+(photo.b-photo.r-.095)*2);\n"
    "            float rim=smoothstep(.82,.98,radius)*(1-smoothstep(.98,1.085,radius));\n"
    "            float h=.085*rim-cavity*(.64+.36*dent);\n"
    "            float2 grad=float2(ddx(h),ddy(h))*min(i.a.z*.095,16);\n"
    "            if(radius>1.09) discard;\n"
    "            float3 normal=normalize(float3(-grad,1));\n"
    "            float relief=dot(normal,float3(-.46,-.56,.69))-.69;\n"
    "            float shade=.66*relief-cavity*(.11+.13*dent)+.045*rim;\n"
    "            float2 offset=float2(0,-h)*min(i.a.z*.021,4);\n"
    "            float3 grain=snowScene.SampleLevel(fs,(i.p.xy+offset)/pd.xy,0).rgb;\n"
    "            float3 tint=lerp(ground,grain,.65)*(1+max(shade,-.63));\n"
    "            return float4(tint,snow*i.b.y*zf*(1-smoothstep(1.02,1.09,radius)));\n"
    "        }\n"
    "        if(i.b.w==5 && pg.z>.5){\n"
    "            float2 where=clamp((i.p.xy-pe.xy)*pe.zw,0.0,pg.xy);\n"
    "            if(zl.Load(int3(int2(where),0))<.99999) discard;\n"
    "        }\n"
    "        if(i.b.w==6){\n"
    "            float lump=length(q)+.12*sin(9*q.x+seed)*cos(7*q.y+age);\n"
    "            return float4(.81,.88,.97,i.b.y*(1-smoothstep(.54,1,lump)));\n"
    "        }\n"
    "        if(i.b.w==4){\n"
    "            float2 w=q+.16*sin(q.yx*4+seed+age*3)+.06*sin(q.yx*11-seed);\n"
    "            float cloud=saturate(1-dot(w,w))*saturate(1-dot(q,q));\n"
    "            cloud*=.73+.17*sin(w.x*14+w.y*9+seed)+.1*sin(w.y*19-age*5);\n"
    "            return float4(.84,.91,.96,i.b.y*cloud*zf);\n"
    "        }\n"
    "        float s,c; sincos(age*.86+seed,s,c);\n"
    "        float2 r=float2(q.x*c-q.y*s,q.y*c+q.x*s);\n"
    "        float shape=frac(seed*3.47);\n"
    "        float dist=length(r);\n"
    "        if(shape<.25) dist=dot(r,r)*1.25;\n"
    "        else if(shape<.5) dist=max(abs(r.y),dot(abs(r),float2(.866,.5)))*1.16;\n"
    "        else if(shape<.75) dist=max(abs(r.x)*(3.4+1.8*c),abs(r.y)*1.08);\n"
    "        else dist=max(max(r.y*1.6,-r.y*1.3),max(r.x*2.1-r.y*.65,-r.x*1.65+r.y*.86));\n"
    "        float f=1-smoothstep(.82-min(.66,1.1/i.a.z),1,dist);\n"
    "        float flash=pow(saturate(c),24)*(.1+.35*i.c.w);\n"
    "        float3 tint=lerp(float3(.85,.92,1),float3(1,.72,.39),saturate(i.c.z));\n"
    "        return float4(tint+flash,i.b.y*zf*f*(.86+.14*c));\n"
    "    }\n"
    "    float ang = (frac(seed * 7.13) - 0.5) * 1.2;\n"
    "    float cs = cos(ang), sn = sin(ang);\n"
    "    q = float2(cs * q.x - sn * q.y, sn * q.x + cs * q.y);\n"
    "    if (frac(seed * 3.7) > 0.5) q.x = -q.x;\n"
    "    float2 lu = saturate(q * 0.5 + 0.5) * 0.99 + 0.005;\n"
    "    float fr = min(i.b.z * 3.3333 + frac(seed * 5.3) * 3.0, 14.99);\n"
    "    float f0 = floor(fr), fm = fr - f0, f1 = min(f0 + 1.0, 15.0);\n"
    "    float2 c0 = float2(fmod(f0, 4.0), floor(f0 / 4.0)), c1 = float2(fmod(f1, 4.0), floor(f1 / 4.0));\n"
    /* the sheet: R = density, G = light from above, B/A = the flow from this frame to the next (0.5 = none, +-16 px of 256 at the ends) */
    "    float2 fl = (ft.Sample(fs, (c0 + lu) * 0.25).ba * 2.0 - 1.0) * 0.0625;\n"
    "    float4 s0 = ft.Sample(fs, (c0 + clamp(lu - fl * fm, 0.005, 0.995)) * 0.25);\n"                 /* the flow carries each frame toward the next: the billows move, they do not just fade in and out */
    "    float4 s1 = ft.Sample(fs, (c1 + clamp(lu + fl * (1.0 - fm), 0.005, 0.995)) * 0.25);\n"
    "    float t = lerp(s0.r, s1.r, fm), g = lerp(s0.g, s1.g, fm);\n"
    "    float a = saturate(t * 1.1) * (1.0 - smoothstep(0.50, 1.0, age)) * i.b.y * zf;\n"
    "    float lit = 0.72 + 0.50 * g;\n"                                                                   /* light from above: lit tops, darker undersides */
    "    return float4(saturate(pc.rgb * (lit * (0.88 + 0.16 * t))), a);\n"
    "}\n";

static ID3D11VertexShader *s_fi_vs;
static ID3D11PixelShader *s_fi_ps;
static ID3D11Buffer *s_fi_buf;
static ID3D11ShaderResourceView *s_fi_srv;
#define FI_MAX 2100
static int s_fi_state;                   /* 0 not tried, 1 up, -1 failed */
static int fi_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd;
    if (s_fi_state)
        return s_fi_state > 0;
    s_fi_state = -1;
    if (FAILED(fxc_compile(k_fi_hlsl, sizeof k_fi_hlsl - 1, "smoke_fi", NULL, NULL, "vsfi", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] smoke batch vs: compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) { ID3D10Blob_Release(err); err = NULL; }
    if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_fi_vs))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    code = NULL;
    if (FAILED(fxc_compile(k_fi_hlsl, sizeof k_fi_hlsl - 1, "smoke_fi", NULL, NULL, "psfi", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] smoke batch ps: compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_fi_ps))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = FI_MAX * 48;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = 16;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_fi_buf)))
        return 0;
    memset(&sd, 0, sizeof sd);
    sd.Format = DXGI_FORMAT_UNKNOWN;
    sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sd.Buffer.FirstElement = 0;
    sd.Buffer.NumElements = FI_MAX * 3;
    if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_fi_buf, &sd, &s_fi_srv)))
        return 0;
    s_fi_state = 1;
    return 1;
}

/* BLOOD MIST atlas (mods\recomp\blood\mist.bin, 3072 x 3072 RGBA8, read by blood_puff.c). Made once, the first frame the Blood style is "Blood mist", so the
 * first hit does not stall on the 37 MB upload. s_mist_state: 0 not tried, 1 up, -1 failed (the old smoke look is used). */
static ID3D11PixelShader *s_mist_ps;                   /* the mist cloud (jet and body) */
static ID3D11ShaderResourceView *s_mist_srv;
static volatile int s_mist_state;
extern unsigned char *blood_mist_load(void);
int nv2a_gpu_mist_ready(void) { return s_mist_state > 0; }
static int mist_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    ID3D11Texture2D *tex = NULL;
    D3D11_TEXTURE2D_DESC td;
    unsigned char *px;
    if (s_mist_state)
        return s_mist_state > 0;
    s_mist_state = -1;
    if (!s_blit_smp)
        return 0;
    px = blood_mist_load();
    if (!px)
        return 0;
    if (FAILED(fxc_compile(k_pf_hlsl, sizeof k_pf_hlsl - 1, "blood_mist", NULL, NULL, "psmist", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] blood mist: compile failed\n%s\n", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        free(px);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_mist_ps))) {
        ID3D10Blob_Release(code);
        s_mist_ps = NULL;
        free(px);
        return 0;
    }
    ID3D10Blob_Release(code);
    memset(&td, 0, sizeof td);
    td.Width = 3072; td.Height = 3072; td.MipLevels = 0; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &tex)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &s_mist_srv))) {
        if (tex) ID3D11Texture2D_Release(tex);
        free(px);
        return 0;
    }
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)tex, 0, NULL, px, 3072 * 4, 0);
    ID3D11DeviceContext_GenerateMips(s_ctx, s_mist_srv);
    ID3D11Texture2D_Release(tex);
    free(px);
    s_mist_state = 1;
    fprintf(stderr, "[MIST] blood mist atlas up (9 clips)\n");
    return 1;
}

static int puff_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    HRESULT hr;

    if (s_pf_state)
        return s_pf_state > 0;
    s_pf_state = -1;
    if (!hud_bar_init())                     /* the blend state lives there */
        return 0;
    hr = fxc_compile(k_pf_hlsl, sizeof k_pf_hlsl - 1, "blood_puff", NULL, NULL, "pspuff", "ps_4_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] blood puff: compile failed (0x%08lX)\n%s\n", (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                        ID3D10Blob_GetBufferSize(code), NULL, &s_pf_ps);
    ID3D10Blob_Release(code);
    if (FAILED(hr))
        return 0;
    code = NULL;
    err = NULL;
    hr = fxc_compile(k_pf_hlsl, sizeof k_pf_hlsl - 1, "smoke_gas", NULL, NULL, "psgas", "ps_4_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {                         /* only the smoke grenade cloud is lost, the blood puffs stay */
        fprintf(stderr, "[NV2A-GPU] smoke cloud: compile failed (0x%08lX)\n%s\n", (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
    } else {
        if (err) ID3D10Blob_Release(err);
        if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_gas_ps)))
            s_gas_ps = NULL;
        ID3D10Blob_Release(code);
    }
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 96;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_pf_cb)))
        return 0;
    s_pf_state = 1;
    return 1;
}

/* The puff constants' depth part (pc[12..23]) and the depth texture at t1. Returns 1 when a fresh copy of the world's depth is there. */
static int pd_bind(const D3D11_VIEWPORT *frame, float *pc)
{
    int ok = s_pd_srv && s_pd_tex && frame->Width >= 1.0f && frame->Height >= 1.0f && s_ao_A > 0.99f && (DWORD)(GetTickCount() - s_pd_stamp) < 200u;
    pc[12] = frame->TopLeftX; pc[13] = frame->TopLeftY;
    pc[14] = ok ? s_pd_uvx * (float)s_pd_w / frame->Width : 0.0f;
    pc[15] = ok ? s_pd_uvy * (float)s_pd_h / frame->Height : 0.0f;
    wd_ab(&pc[16], &pc[17]); pc[18] = 0.0f; pc[19] = 0.0f;
    pc[20] = (float)s_pd_w - 1.0f; pc[21] = (float)s_pd_h - 1.0f; pc[22] = pc[23] = 0.0f;
    pc[22] = s_pd_late_ok ? 1.0f : 0.0f;
    if (ok) {
        ID3D11ShaderResourceView *two[2];
        two[0] = s_pd_srv;
        two[1] = s_pd_late_ok ? s_pd2_srv : s_pd_srv;
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 1, 2, two);
    }
    return ok;
}
static void pd_unbind(int ok)
{
    ID3D11ShaderResourceView *nosrv[2] = { NULL, NULL };
    if (ok)
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 1, 2, nosrv);
}

/* BLOOD FLOW (mygame blood_flow.c, version 2): wall patches of 1.0 x 1.5 m, one world-space quad each (the four corners are
 * projected by the game thread's camera; w = view depth, so the picture is perspective-correct). The image of a patch (512 x 768
 * RG8: R = thickness / 4, G = wall mask) is uploaded when it changed; the moving drip beads come as a short list and are added in
 * the shader. Shaded wet: sharp edge, rounded surface from the thickness gradient, a highlight, darker where thick, darker with age.
 * Same depth test as the puffs (the wall itself is allowed 5 cm). */
typedef struct {
    float sx[4], sy[4], cz[4];
    const uint8_t *img;
    int slot;
    unsigned rev;
    float age, seed, alpha, depth;
    float lp[3], vp[3];
    float heads[8][4];
    float ur[4];
    const uint8_t *wet;                 /* 256 x 384: when each cell got blood (quarter seconds after the patch's wet base) */
    float wage, dry;                    /* seconds since that base; seconds a thin film takes to dry */
    float k;                              /* size factor of the patch (blood_flow.c) */
    unsigned serial;                      /* another patch in this slot: the whole image is new */
    int box[4];                           /* the cells that hold blood, x0 y0 x1 y1 (inclusive): nothing outside them ever changes after the patch's first upload */
} BloodFlowDraw;
#define FL_SLOTS 96                         /* = BF_MAX of blood_flow.c: a wall that is hit often keeps all its stains (was 12; a slot's textures are made when it is first drawn) */
extern int blood_flow_collect(BloodFlowDraw *out, int max, float aspect);

static const char k_fl_hlsl[] =
    "cbuffer P : register(b1) { float4 pa; float4 pc; float4 pd; float4 pe; float4 pf; float4 pg; };\n"      /* pa = age, seed, alpha, 0; pc = blood colour; pd = light in the patch frame; pe, pf, pg = the depth part, as in the puff shaders */
    "cbuffer Q : register(b2) { float4 cr[4]; float4 vpv; float4 hd[8]; };\n"                                  /* the four corners (picture x, y, view depth); the eye in the patch frame; the moving beads (u, v, radius m, thickness) */
    "Texture2D ft : register(t0);\n"
    "SamplerState fs : register(s0);\n"
    "Texture2D<float> zt : register(t1);\n"
    "Texture2D<float> zl : register(t2);\n"
    "Texture2D<float> zh : register(t3);\n"
    "Texture2D<float> wt : register(t4);\n"                                                                    /* when each cell got blood (R8, quarter seconds) */
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float cz : TEXCOORD1; };\n"
    "VO vsfl(uint vid : SV_VertexID)\n"
    "{\n"
    "    uint ix[6] = { 0, 1, 2, 2, 1, 3 };\n"
    "    uint k = ix[vid];\n"
    "    float3 c = cr[k].xyz;\n"
    "    VO o;\n"
    "    o.p = float4((c.x * 2.0 - 1.0) * c.z, (1.0 - c.y * 2.0) * c.z, 0.0, c.z);\n"
    "    o.uv = float2((k & 1) ? cr[1].w : cr[0].w, (k & 2) ? cr[3].w : cr[2].w);\n"
    "    o.cz = c.z;\n"
    "    return o;\n"
    "}\n"
    "float zvis(float2 pos, float dep)\n"
    "{\n"
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    float e = zt.Load(int3(int2(t), 0)) - pf.x;\n"
    "    float r = 1.0;\n"
    "    if (e <= -1e-7) r = saturate((pf.y / e - dep) / 0.03 + 0.3);\n"                                      /* the surface seen there, against this pixel of the wall (dep = 5 cm in front of it) */
    "    if (pg.z > 0.5 && zl.Load(int3(int2(t), 0)) < 0.99999) r = 0.0;\n"                       /* the gun drawn after the world hides it */
    "    if (pg.w > 0.5 && zh.Load(int3(int2(t), 0)) < 0.99999 && zl.Load(int3(int2(t), 0)) >= 0.99999) r = 0.0;\n"   /* the HUD: drawn after the gun, it wrote depth, so the plane at present time has it and the weapon-only plane does not */
    "    return r;\n"
    "}\n"
    "float field(float2 uv)\n"                                                                                 /* thickness: the image, and the round beads of the drips that are still running */
    "{\n"
    "    float h = ft.SampleLevel(fs, uv, 0).r * 4.0;\n"
    "    for (int k = 0; k < 8; k++) {\n"
    "        float2 d = (uv - hd[k].xy) * float2(1.0, 1.5);\n"
    "        float q = dot(d, d) / (hd[k].z * hd[k].z + 1e-9);\n"
    "        if (hd[k].w > 0.0 && q < 1.0) h = max(h, hd[k].w * sqrt(1.0 - q));\n"
    "    }\n"
    "    return h;\n"
    "}\n"
    "float hsh(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }\n"
    "float vn(float2 p)\n"
    "{\n"
    "    float2 i = floor(p), f = frac(p);\n"
    "    f = f * f * (3.0 - 2.0 * f);\n"
    "    return lerp(lerp(hsh(i), hsh(i + float2(1.0, 0.0)), f.x), lerp(hsh(i + float2(0.0, 1.0)), hsh(i + float2(1.0, 1.0)), f.x), f.y);\n"
    "}\n"
    "float bead(float2 uv)\n"                                                                                 /* 1 inside a drip bead that is still running: always wet */
    "{\n"
    "    float r = 0.0;\n"
    "    for (int k = 0; k < 8; k++) {\n"
    "        float2 d = (uv - hd[k].xy) * float2(1.0, 1.5);\n"
    "        float q = dot(d, d) / (hd[k].z * hd[k].z + 1e-9);\n"
    "        if (hd[k].w > 0.0 && q < 1.0) r = 1.0;\n"
    "    }\n"
    "    return r;\n"
    "}\n"
    /* Two passes (pa.w = 0, 1) like the pool: 1. MULTIPLY: the wall's own picture is tinted by a thin film of blood (Beer-Lambert: red
     * passes, green and blue are soaked up), light and see-through when fresh; 2. a faint colour wash, so it still shows on dark walls.
     * No gloss: walls soak blood in. Every cell dries from the moment it got blood (wt = that time, vpv.w = now on the same clock, pc.a =
     * seconds a thin film takes): the thin parts and the edges dry first, the dry film is thinner, browner, rim darker, ragged, and shows the wall. */
    /* a patch bigger than normal (pd.w = its factor) reaches past the wall's end: no blood where the surface seen is well behind the wall's plane, or is the sky */
    "float zback(float2 pos, float cz, float fwz)\n"
    "{\n"
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    float e = zt.Load(int3(int2(t), 0)) - pf.x;\n"
    "    if (e > -1e-7) return 0.0;\n"
    "    float tol = 0.14 / max(vpv.z, 0.15) + 2.0 * fwz;\n"
    "    return saturate((cz + tol - pf.y / e) / 0.04 + 1.0);\n"
    "}\n"
    "float4 psfl(VO i) : SV_Target\n"
    "{\n"
    "    float fwz = fwidth(i.cz);\n"
    "    float zf = zvis(i.p.xy, i.cz - clamp(0.02 / max(vpv.z, 0.01), pd.w > 2.0 ? 0.10 : 0.05, 2.0));\n"       /* along the wall its small relief is far along the view: the allowance is 2 cm of height, as for the pools */
    "    if (pd.w > 1.0) zf *= zback(i.p.xy, i.cz, fwz);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float m = ft.Sample(fs, i.uv).g;\n"
    "    float t = field(i.uv);\n"
    "    float cellage = max(0.0, vpv.w - wt.SampleLevel(fs, i.uv, 0).r * 63.75) * (1.0 - bead(i.uv));\n"
    "    float dry = saturate(cellage / pc.a);\n"
    "    float thick = saturate(t / 2.5);\n"
    "    float dl = saturate(dry * 1.5 - thick * 0.5);\n"
    "    float rag = (vn(i.uv * float2(220.0, 330.0) + pa.y) - 0.5) * (0.05 + 0.35 * dl);\n"                  /* the dried film is torn at the edge */
    "    float edge = 0.22 + 0.22 * dl;\n"                                                                      /* and draws back a little */
    "    float fw = max(fwidth(t) * 0.8, 0.02);\n"
    "    float cov = smoothstep(edge + rag - fw, edge + rag + fw, t) * m;\n"
    "    if (cov <= 0.004) discard;\n"
    "    float a = zf * pa.z;\n"
    "    float3 bw = clamp(pc.rgb, 0.05, 1.0);\n"
    "    float3 dc = clamp(pc.rgb * float3(0.85, 3.0, 2.2) + float3(0.0, 0.03, 0.02), 0.05, 1.0);\n"           /* the dried colour: browner, lighter */
    "    float3 kk = lerp(-log(bw), -log(dc), dl) * 0.32;\n"
    "    float teff = (0.40 + 0.85 * t) * (1.0 - 0.55 * dl);\n"
    "    float ring = 1.0 - smoothstep(0.0, 0.9, t - edge);\n"
    "    float grain = 0.5 * vn(i.uv * float2(1000.0, 1500.0) + pa.y) + 0.5 * vn(i.uv * float2(300.0, 450.0) + 3.0);\n"
    "    float3 mulc = exp(-teff * kk) * (1.0 - dl * 0.22 * ring) * lerp(1.0, 0.86 + 0.28 * grain, dl);\n"
    "    if (pa.w < 0.5) return float4(lerp(float3(1.0, 1.0, 1.0), mulc, saturate(cov * a)), 1.0);\n"
    "    float ex = 1.5 / 512.0, ey = 1.5 / 768.0;\n"
    "    float tx = field(i.uv + float2(ex, 0)) - field(i.uv - float2(ex, 0));\n"
    "    float ty = field(i.uv + float2(0, ey)) - field(i.uv - float2(0, ey));\n"
    "    float3 nn = normalize(float3(-tx, -ty, 1.0 / (1.4 * (1.0 - 0.6 * dl))));\n"                           /* rounded where the thickness changes, flatter when dry */
    "    float diff = saturate(dot(nn, normalize(pd.xyz)));\n"
    "    float3 col = lerp(bw * lerp(1.0, 0.70, thick), dc * 0.85, dl) * (0.86 + 0.26 * diff * (1.0 - 0.5 * dl)) * lerp(1.0, 0.85 + 0.3 * grain, dl);\n"
    "    float al = cov * lerp(lerp(0.11, 0.25, thick), lerp(0.05, 0.12, thick), dl) * a;\n"
    "    return float4(saturate(col), al);\n"
    "}\n";

static ID3D11VertexShader *s_fl_vs;
static ID3D11PixelShader *s_fl_ps;
static ID3D11Buffer *s_fl_cb;
static ID3D11RasterizerState *s_fl_rs;
static ID3D11Texture2D *s_fl_tex[FL_SLOTS];
static ID3D11ShaderResourceView *s_fl_srv[FL_SLOTS];
static ID3D11Texture2D *s_fl_wtex[FL_SLOTS];                  /* the wet-time maps (256 x 384 R8) */
static ID3D11ShaderResourceView *s_fl_wsrv[FL_SLOTS];
static ID3D11BlendState *s_fl_mul;                      /* the multiply pass: dest = dest * source colour */
static unsigned s_fl_rev[FL_SLOTS], s_fl_ser[FL_SLOTS];
static int s_fl_state;

/* the two textures of a slot (0.9 MB), made when it is first needed; 0 = the card gave none */
static int flow_slot(int i)
{
    D3D11_TEXTURE2D_DESC td;
    if (s_fl_wsrv[i])
        return 1;
    memset(&td, 0, sizeof td);
    td.Width = 512; td.Height = 768; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (!s_fl_tex[i] && FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_fl_tex[i])))
        return 0;
    if (!s_fl_srv[i] && FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_fl_tex[i], NULL, &s_fl_srv[i])))
        return 0;
    td.Width = 256; td.Height = 384; td.Format = DXGI_FORMAT_R8_UNORM;
    if (!s_fl_wtex[i] && FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_fl_wtex[i])))
        return 0;
    return SUCCEEDED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_fl_wtex[i], NULL, &s_fl_wsrv[i]));
}

static int flow_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_RASTERIZER_DESC rd;
    int i;
    if (s_fl_state)
        return s_fl_state > 0;
    s_fl_state = -1;
    if (!puff_init())
        return 0;
    if (FAILED(fxc_compile(k_fl_hlsl, sizeof k_fl_hlsl - 1, "blood_flow", NULL, NULL, "vsfl", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] blood flow vs: compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) { ID3D10Blob_Release(err); err = NULL; }
    if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_fl_vs))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    code = NULL;
    if (FAILED(fxc_compile(k_fl_hlsl, sizeof k_fl_hlsl - 1, "blood_flow", NULL, NULL, "psfl", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] blood flow ps: compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_fl_ps))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 208;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_fl_cb)))
        return 0;
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(ID3D11Device_CreateRasterizerState(s_dev, &rd, &s_fl_rs)))
        return 0;
    for (i = 0; i < 4; i++)                                 /* the first few now, the rest when a wall needs them */
        if (!flow_slot(i))
            return 0;
    {
        D3D11_BLEND_DESC bl;
        memset(&bl, 0, sizeof bl);
        bl.RenderTarget[0].BlendEnable = TRUE;
        bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;
        bl.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
        bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
        bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
        if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_fl_mul)))
            return 0;
    }
    s_fl_state = 1;
    return 1;
}

/* a patch's two images into its slot: whole when the slot holds another patch, else only the part that has blood (the rest cannot have changed) */
static void flow_upload(int sl, const BloodFlowDraw *b)
{
    const int *q = b->box;
    if (s_fl_ser[sl] != b->serial) {
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_fl_tex[sl], 0, NULL, b->img, 1024, 0);
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_fl_wtex[sl], 0, NULL, b->wet, 256, 0);
    } else if (s_fl_rev[sl] != b->rev && q[2] >= q[0] && q[3] >= q[1]) {
        D3D11_BOX bx;
        bx.front = 0; bx.back = 1;
        bx.left = (UINT)q[0]; bx.top = (UINT)q[1]; bx.right = (UINT)q[2] + 1u; bx.bottom = (UINT)q[3] + 1u;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_fl_tex[sl], 0, &bx, b->img + bx.top * 1024u + bx.left * 2u, 1024, 0);
        bx.left >>= 1; bx.top >>= 1; bx.right = ((UINT)q[2] >> 1) + 1u; bx.bottom = ((UINT)q[3] >> 1) + 1u;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_fl_wtex[sl], 0, &bx, b->wet + bx.top * 256u + bx.left, 256, 0);
    }
    s_fl_ser[sl] = b->serial;
    s_fl_rev[sl] = b->rev;
}

static volatile int s_fl_pass_ran;      /* flow_pass drew this frame inside the game picture: the present-time draw below is skipped once */

/* The draws of every patch (state already set: target, viewport, shaders). pc = the 24 puff constants with the depth part filled in;
 * uvx, uvy = the part of the target the picture covers (corners are given as fractions of the picture). */
static void flow_emit(const BloodFlowDraw *buf, int n, float *pc, float uvx, float uvy)
{
    gp_set(GP_WALLBLOOD);
    float q[52];
    int i, k, pass;
    for (i = 0; i < n; i++) {
        int sl = buf[i].slot;
        if (sl < 0 || sl >= FL_SLOTS || !flow_slot(sl))
            continue;
        flow_upload(sl, &buf[i]);
        pc[0] = buf[i].age; pc[1] = buf[i].seed; pc[2] = buf[i].alpha;
        pc[7] = buf[i].dry;
        pc[8] = buf[i].lp[0]; pc[9] = buf[i].lp[1]; pc[10] = buf[i].lp[2]; pc[11] = buf[i].k > 1.0f ? buf[i].k : 0.0f;
        for (k = 0; k < 4; k++) {
            q[k * 4 + 0] = buf[i].sx[k] * uvx; q[k * 4 + 1] = buf[i].sy[k] * uvy; q[k * 4 + 2] = buf[i].cz[k]; q[k * 4 + 3] = buf[i].ur[k];
        }
        q[16] = buf[i].vp[0]; q[17] = buf[i].vp[1]; q[18] = buf[i].vp[2]; q[19] = buf[i].wage;
        memcpy(q + 20, buf[i].heads, sizeof buf[i].heads);
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_fl_cb, 0, NULL, q, 0, 0);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_fl_srv[sl]);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 4, 1, &s_fl_wsrv[sl]);
        for (pass = 0; pass < 2; pass++) {
            pc[3] = (float)pass;                                       /* 0 = the multiply, 1 = the faint colour wash */
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pf_cb, 0, NULL, pc, 0, 0);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, pass ? s_hb_bs : s_fl_mul, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_Draw(s_ctx, 6, 0);
        }
    }
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
}

static void flow_state(void)
{
    ID3D11DeviceContext_RSSetState(s_ctx, s_fl_rs);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_fl_vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 2, 1, &s_fl_cb);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_fl_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_pf_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 2, 1, &s_fl_cb);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
}

/* BLOOD POOLS (mygame blood_pool.c): the pool that spreads under a dead soldier, then dries. One world-space polygon each (the part of a
 * 1.6 m floor patch that holds blood, clipped to the near plane: up to 5 corners, drawn as a 3-triangle fan), the 160 x 160 RG8 image (R = thickness / 6 mm,
 * G = floor mask) is uploaded when it changed. Two draws a pool, the same depth planes as the flow patches: 1. a MULTIPLY (the floor's own
 * picture stays and is tinted: dark wet blood at first, a thin reddish film when dry), 2. an alpha pass with the colour wash and the wet gloss
 * (the highlight comes from the thickness gradient plus a slow ripple; it fades as it dries). */
typedef struct {
    float sx[5], sy[5], cz[5], u[5], v[5];
    int nv;
    const uint8_t *img;
    int slot;
    unsigned rev;
    float age, seed, dry, wetfade;
    float lp[3], vp[3];
    float eh;
    float vis[81];                              /* the game's world rays: 1 = the eye sees that point of the patch (9 x 9 grid) */
} BloodPoolDraw;
extern int blood_pool_collect(BloodPoolDraw *out, int max);
#define PL_SLOTS 112                        /* = PL_MAX of blood_pool.c */

static const char k_pl_hlsl[] =
    "cbuffer P : register(b1) { float4 pa; float4 pc; float4 pd; float4 pe; float4 pf; float4 pg; };\n"
    "cbuffer Q : register(b2) { float4 cr[5]; float4 cv[5]; float4 vpv; float4 pp; float4 vg[21]; };\n"        /* the corners (picture x, y, view depth, patch u) and their v; the eye in the patch frame; pp = dry, pass; vg = the 9 x 9 ray answers */
    "Texture2D ft : register(t0);\n"
    "SamplerState fs : register(s0);\n"
    "Texture2D<float> zt : register(t1);\n"
    "Texture2D<float> zl : register(t2);\n"
    "Texture2D<float> zh : register(t3);\n"
    "struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float cz : TEXCOORD1; };\n"
    "VO vspl(uint vid : SV_VertexID)\n"
    "{\n"
    "    uint ix[9] = { 0, 1, 2, 0, 2, 3, 0, 3, 4 };\n"
    "    uint k = ix[vid];\n"
    "    float3 c = cr[k].xyz;\n"
    "    VO o;\n"
    "    o.p = float4((c.x * 2.0 - 1.0) * c.z, (1.0 - c.y * 2.0) * c.z, 0.0, c.z);\n"
    "    o.uv = float2(cr[k].w, cv[k].x);\n"
    "    o.cz = c.z;\n"
    "    return o;\n"
    "}\n"
    "float zvis(float2 pos, float dep)\n"
    "{\n"
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    float e = zt.Load(int3(int2(t), 0)) - pf.x;\n"
    "    float r = 1.0;\n"
    "    if (e <= -1e-7) r = saturate((pf.y / e - dep) / 0.03 + 0.3);\n"
    "    if (pg.z > 0.5 && zl.Load(int3(int2(t), 0)) < 0.99999) r = 0.0;\n"
    "    if (pg.w > 0.5 && zh.Load(int3(int2(t), 0)) < 0.99999 && zl.Load(int3(int2(t), 0)) >= 0.99999) r = 0.0;\n"
    "    return r;\n"
    "}\n"
    "float hsh(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }\n"
    "float vn(float2 p)\n"
    "{\n"
    "    float2 i = floor(p), f = frac(p);\n"
    "    f = f * f * (3.0 - 2.0 * f);\n"
    "    return lerp(lerp(hsh(i), hsh(i + float2(1.0, 0.0)), f.x), lerp(hsh(i + float2(0.0, 1.0)), hsh(i + float2(1.0, 1.0)), f.x), f.y);\n"
    "}\n"
    "float th(float2 uv) { return ft.SampleLevel(fs, uv, 0).r * 6.0; }\n"
    "float vgf(int i) { return vg[i >> 2][i & 3]; }\n"
    "float vsamp(float2 uv)\n"                                                                                 /* the ray answers, bilinear over the 9 x 9 grid */
    "{\n"
    "    float2 g = saturate(uv) * 8.0;\n"
    "    int2 i0 = min(int2(g), int2(7, 7));\n"
    "    float2 f = g - float2(i0);\n"
    "    f = f * f * (3.0 - 2.0 * f);\n"
    "    int b = i0.y * 9 + i0.x;\n"
    "    return lerp(lerp(vgf(b), vgf(b + 1), f.x), lerp(vgf(b + 9), vgf(b + 10), f.x), f.y);\n"
    "}\n"
    "float4 pspl(VO i) : SV_Target\n"
    "{\n"
    "    float dry = pp.x;\n"
    /* THE FLOOR IS NOT A PLANE (2026-12-23, his report: spots vanish at some angles). The pool is one flat sheet, the floor under it has bumps. Seen
     * from above a bump of 2 cm is 2 cm nearer to the eye than the sheet; seen from far away or lying down the same bump is 2 cm * (view depth / the
     * eye's height over the floor), 30 cm at 20 m, and the 5 cm allowed here hid the pool. So the allowance is a HEIGHT of 2.5 cm, turned into depth. */
    "    float zf = zvis(i.p.xy, i.cz - clamp(0.025 * i.cz / max(vpv.w, 0.05), 0.05, 4.0)) * smoothstep(0.30, 0.70, vsamp(i.uv) + (vn(i.uv * 34.0 + pa.y) - 0.5) * 0.40);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float2 g = ft.Sample(fs, i.uv).rg;\n"
    "    float m = smoothstep(0.35, 0.65, g.g);\n"
    "    float t = g.r * 6.0;\n"
    "    float rag = (vn(i.uv * 190.0 + pa.y) - 0.5) * (0.10 + 0.50 * dry);\n"                                  /* a ragged edge, more torn when dry */
    "    float edge = 0.10 + 0.55 * dry;\n"                                                                      /* the dried film draws back a little */
    "    float fw = max(fwidth(t) * 0.8, 0.03);\n"
    "    float cov = smoothstep(edge + rag - fw, edge + rag + fw, t) * m;\n"
    "    if (cov <= 0.004) discard;\n"
    "    float e = 1.0 / 160.0;\n"
    "    float tx = th(i.uv + float2(e, 0.0)) - th(i.uv - float2(e, 0.0));\n"
    "    float ty = th(i.uv + float2(0.0, e)) - th(i.uv - float2(0.0, e));\n"
    "    float2 rp = (float2(vn(i.uv * 55.0 + pa.x * 0.7), vn(i.uv * 55.0 + 17.0 - pa.x * 0.6)) - 0.5) * 0.10 * (1.0 - dry);\n"      /* a slow shimmer on the wet surface */
    "    float3 nn = normalize(float3(-tx * 0.9 + rp.x, -ty * 0.9 + rp.y, 1.0));\n"
    "    float thick = saturate(t / 3.5);\n"
    "    float dl = saturate(dry * 1.5 - thick * 0.5);\n"                                                        /* the thin edge dries first, the thick middle last */
    "    float ring = 1.0 - smoothstep(0.0, 1.4, t - edge);\n"
    "    float grain = 0.5 * vn(i.uv * 420.0 + pa.y) + 0.5 * vn(i.uv * 130.0 + 3.0);\n"
    "    float3 mw = lerp(float3(0.50, 0.10, 0.09), float3(0.17, 0.012, 0.012), thick);\n"
    "    float3 md = float3(0.80, 0.38, 0.34) * (1.0 - 0.30 * ring) * (0.88 + 0.24 * grain);\n"
    "    float3 mulc = lerp(mw, md, dl);\n"
    "    if (pp.y < 0.5) return float4(lerp(float3(1.0, 1.0, 1.0), mulc, saturate(cov * zf)), 1.0);\n"
    "    float3 L = normalize(pd.xyz), V = normalize(vpv.xyz), H = normalize(L + V);\n"
    "    float diff = saturate(dot(nn, L));\n"
    "    float3 col = pc.rgb * lerp(1.1, 0.5, thick) * lerp(1.0, 0.60, dl) * (0.75 + 0.35 * diff) * lerp(1.0, 0.85 + 0.3 * grain, dl);\n"
    "    float spec = pow(saturate(dot(nn, H)), 60.0) * saturate(t * 1.2) * (1.0 - dl);\n"
    "    col += spec * float3(1.0, 0.85, 0.82);\n"
    "    float a = cov * lerp(0.62, 0.16, dl) * zf;\n"
    "    return float4(saturate(col), saturate(a + spec * cov * 0.6 * zf));\n"
    "}\n";

static ID3D11VertexShader *s_pl_vs;
static ID3D11PixelShader *s_pl_ps;
static ID3D11Buffer *s_pl_cb;
static ID3D11BlendState *s_pl_mul;
static ID3D11Texture2D *s_pl_tex[PL_SLOTS];
static ID3D11ShaderResourceView *s_pl_srv[PL_SLOTS];
static unsigned s_pl_rev[PL_SLOTS];
static int s_pl_state;

static int pool_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_BLEND_DESC bl;
    int i;
    if (s_pl_state)
        return s_pl_state > 0;
    s_pl_state = -1;
    if (!flow_init())
        return 0;
    if (FAILED(fxc_compile(k_pl_hlsl, sizeof k_pl_hlsl - 1, "blood_pool", NULL, NULL, "vspl", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] blood pool vs: compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) { ID3D10Blob_Release(err); err = NULL; }
    if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_pl_vs))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    code = NULL;
    if (FAILED(fxc_compile(k_pl_hlsl, sizeof k_pl_hlsl - 1, "blood_pool", NULL, NULL, "pspl", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        fprintf(stderr, "[NV2A-GPU] blood pool ps: compile failed%s%s\n", err ? "\n" : "", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_pl_ps))) {
        ID3D10Blob_Release(code);
        return 0;
    }
    ID3D10Blob_Release(code);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 528;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_pl_cb)))
        return 0;
    memset(&bl, 0, sizeof bl);
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ZERO;                       /* the multiply pass: dest = dest * source colour */
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_COLOR;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_pl_mul)))
        return 0;
    for (i = 0; i < PL_SLOTS; i++)
        s_pl_rev[i] = 0xFFFFFFFFu;
    s_pl_state = 1;
    return 1;
}

/* a pool's picture is made when the pool is first drawn */
static int pool_slot(int i)
{
    D3D11_TEXTURE2D_DESC td;
    if (s_pl_srv[i])
        return 1;
    memset(&td, 0, sizeof td);
    td.Width = 160; td.Height = 160; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (!s_pl_tex[i] && FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_pl_tex[i])))
        return 0;
    return SUCCEEDED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_pl_tex[i], NULL, &s_pl_srv[i]));
}

/* the pools' draws (the flow state is already set: target, viewport, depth planes); leaves the flow's blend state set */
static void pool_emit(const BloodPoolDraw *buf, int n, float *pc, float uvx, float uvy)
{
    gp_set(GP_POOL);
    float q[132];
    int i, k, pass;
    ID3D11DeviceContext_VSSetShader(s_ctx, s_pl_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_pl_ps, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 2, 1, &s_pl_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 2, 1, &s_pl_cb);
    for (i = 0; i < n; i++) {
        int sl = buf[i].slot;
        if (sl < 0 || sl >= PL_SLOTS || !pool_slot(sl))
            continue;
        if (s_pl_rev[sl] != buf[i].rev) {
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pl_tex[sl], 0, NULL, buf[i].img, 320, 0);
            s_pl_rev[sl] = buf[i].rev;
        }
        pc[0] = buf[i].age; pc[1] = buf[i].seed; pc[2] = 1.0f; pc[3] = 0.0f;
        pc[8] = buf[i].lp[0]; pc[9] = buf[i].lp[1]; pc[10] = buf[i].lp[2]; pc[11] = 0.0f;
        memset(q, 0, sizeof q);
        for (k = 0; k < 5; k++) {
            q[k * 4 + 0] = buf[i].sx[k] * uvx; q[k * 4 + 1] = buf[i].sy[k] * uvy; q[k * 4 + 2] = buf[i].cz[k]; q[k * 4 + 3] = buf[i].u[k];
            q[20 + k * 4] = buf[i].v[k];
        }
        q[40] = buf[i].vp[0]; q[41] = buf[i].vp[1]; q[42] = buf[i].vp[2]; q[43] = buf[i].eh;
        q[44] = buf[i].dry;
        memcpy(q + 48, buf[i].vis, sizeof buf[i].vis);                  /* vg: 81 floats at register 12 on (21 float4) */
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pf_cb, 0, NULL, pc, 0, 0);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_pl_srv[sl]);
        for (pass = 0; pass < 2; pass++) {
            q[45] = (float)pass;
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pl_cb, 0, NULL, q, 0, 0);
            ID3D11DeviceContext_OMSetBlendState(s_ctx, pass ? s_hb_bs : s_pl_mul, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_Draw(s_ctx, 9, 0);
        }
    }
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
}

/* The pools are drawn EARLY: at the weapon pass's depth clear, right after the world's depth was copied (pd_capture). Everything the game draws
 * after the clear (the soldiers, so the dead one lying in his own pool, the pickups, the props it draws late, the gun) then simply paints over
 * them, in the order a floor decal is meant to have; the world's depth plane still hides the pool behind walls and objects. The flow patches
 * (wall drips) stay at the END marker with the late plane. If this cannot run, flow_late draws the pools (the old way). */
static void pool_early(GpuSurf *cs, GpuDepth *z)
{
    GpuSurf *s = s_ao_s;
    static BloodPoolDraw pbuf[PL_SLOTS];            /* 2026-12-23: every pool in view (16 were drawn, the oldest first: with 16 old ones in view the new ones vanished) */
    static BloodFlowDraw fbuf[FL_SLOTS];
    float pc[24];
    int np = 0, nf = 0, rgb[3], usemark;
    UINT W, H;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *zs[3];
    if (!game_blood_fx_get() || s_on <= 0 || !blood_fx_floor_wall() || s_fl_done == s_frame || s_pl_done == s_frame)
        return;
    if (!s || cs != s || !s->used || !s->rtv || s->tex != s_ao_key_tex || !(s_ao_A > 0.99f) || !s_pd_srv)
        return;
    if (nv2a_gpu_world_view_age() > 30u || SC_W(s->d.width) != s_pd_w || SC_H(s->d.height) != s_pd_h || !flow_init())
        return;
    if (blood_pool_any() && pool_init())
        np = blood_pool_collect(pbuf, PL_SLOTS);
    nf = blood_flow_collect(fbuf, FL_SLOTS, 1.0f);
    if (np <= 0 && nf <= 0)
        return;
    s_pl_done = s_frame;
    s_fl_done = s_frame;                                            /* flow_late leaves both out this frame */
    W = SC_W(s->d.width);
    H = SC_H(s->d.height);
    memset(pc, 0, sizeof pc);
    rgb[0] = 150; rgb[1] = 12; rgb[2] = 12;
    game_blood_stain_rgb(rgb);
    pc[4] = (float)rgb[0] / 255.0f; pc[5] = (float)rgb[1] / 255.0f; pc[6] = (float)rgb[2] / 255.0f;
    pc[12] = 0.0f; pc[13] = 0.0f; pc[14] = 1.0f; pc[15] = 1.0f;
    wd_ab(&pc[16], &pc[17]);
    pc[20] = (float)s_pd_w - 1.0f; pc[21] = (float)s_pd_h - 1.0f;
    pc[22] = 0.0f; pc[23] = 0.0f;                                   /* no late plane yet: whatever is drawn later covers the pool */
    vp.TopLeftX = 0.0f; vp.TopLeftY = 0.0f; vp.Width = (float)W; vp.Height = (float)H; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    /* what the game drew BEFORE this clear without leaving it in the world depth (the dead soldiers, the pickup icons) carries the
     * AO_NOSHADE_BIT stencil mark (see draw_common): the pool is not drawn over those pixels */
    usemark = (s_ao_marked && z && z->dsv_ro && s_ao_dss_skip && s == s_ao_s) ? 1 : 0;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, usemark ? z->dsv_ro : NULL);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    flow_state();
    if (usemark)
        ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, s_ao_dss_skip, AO_NOSHADE_BIT);
    zs[0] = s_pd_srv; zs[1] = s_pd_srv; zs[2] = s_pd_srv;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 1, 3, zs);
    if (np > 0) {
        pool_emit(pbuf, np, pc, s_pd_uvx, s_pd_uvy);
        if (nf > 0) {
            flow_state();                                           /* the flow shaders and constants back (that also resets the stencil state) */
            if (usemark)
                ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, s_ao_dss_skip, AO_NOSHADE_BIT);
        }
    }
    if (nf > 0)
        flow_emit(fbuf, nf, pc, s_pd_uvx, s_pd_uvy);                /* the wall blood, drawn here too: whatever the game draws after the clear covers it */
    {
        ID3D11ShaderResourceView *none[5] = { NULL, NULL, NULL, NULL, NULL };
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 5, none);
    }
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    bind_forget();
    s->dirty = 1;
    {
        static DWORD lastlog;
        if (GetTickCount() - lastlog > 3000u) {
            lastlog = GetTickCount();
            fprintf(stderr, "[FLOWPASS] depth clear: %d pools + %d wall patches drawn before the soldiers and the weapon (stencil marks %u, used %d)\n", np, nf,
                    (unsigned)s_ao_marked, usemark);
        }
    }
}

#include "nv2a_gib.inc"

/* In the game's own picture: at the weapon pass's END marker (nv2a_gpu_pd_late, before the HUD), right after the two depth copies. The patches
 * are drawn into the scene target with the world's depth (copied at the depth clear) and the late plane (the gun and everything the game
 * draws after the clear: soldiers, pickups) as occluders. The HUD is drawn over them afterwards, so nothing needs a mask for it. If this
 * cannot run, the present-time draw below is the fallback. */
static void flow_late(void)
{
    GpuSurf *s = s_ao_s;
    static BloodFlowDraw buf[FL_SLOTS];
    static BloodPoolDraw pbuf[PL_SLOTS];
    float pc[24];
    int n, np = 0, rgb[3];
    UINT W, H;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *zs[3];
    static DWORD lastlog;
    int why = 0;
    if (!game_blood_fx_get() || s_on <= 0 || s_fl_done == s_frame)
        return;
    if (!s_pd_late_ok || !s_pd_srv || !s_pd2_srv) why = 1;
    else if (nv2a_gpu_world_view_age() > 30u) why = 2;
    else if (!s || !s->used || !s->rtv || s->tex != s_ao_key_tex) why = 3;
    else if (!(s_ao_A > 0.99f)) why = 4;
    else if (SC_W(s->d.width) != s_pd_w || SC_H(s->d.height) != s_pd_h) why = 5;
    else if ((DWORD)(GetTickCount() - s_pd_stamp) > 200u) why = 6;
    else if (!flow_init()) why = 7;
    if (why) {
        if (GetTickCount() - lastlog > 3000u && (blood_flow_any() || blood_pool_any())) {
            lastlog = GetTickCount();
            fprintf(stderr, "[FLOWPASS] skipped (why=%d): nothing drawn this frame\n", why);
        }
        return;
    }
    n = blood_flow_collect(buf, FL_SLOTS, 1.0f);
    if (blood_pool_any() && s_pl_done != s_frame && pool_init())
        np = blood_pool_collect(pbuf, PL_SLOTS);
    if (n <= 0 && np <= 0)
        return;
    s_fl_done = s_frame;
    W = SC_W(s->d.width);
    H = SC_H(s->d.height);
    memset(pc, 0, sizeof pc);
    rgb[0] = 150; rgb[1] = 12; rgb[2] = 12;
    game_blood_stain_rgb(rgb);
    pc[4] = (float)rgb[0] / 255.0f; pc[5] = (float)rgb[1] / 255.0f; pc[6] = (float)rgb[2] / 255.0f;
    pc[12] = 0.0f; pc[13] = 0.0f; pc[14] = 1.0f; pc[15] = 1.0f;     /* pe: the depth planes have the target's own pixels */
    wd_ab(&pc[16], &pc[17]);                               /* pf: the depth mapping */
    pc[20] = (float)s_pd_w - 1.0f; pc[21] = (float)s_pd_h - 1.0f;   /* pg: last texel */
    pc[22] = 1.0f;                                                  /* pg.z: the late plane hides it (gun, soldiers, pickups) */
    vp.TopLeftX = 0.0f; vp.TopLeftY = 0.0f; vp.Width = (float)W; vp.Height = (float)H; vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s->rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    flow_state();
    zs[0] = s_pd_srv; zs[1] = s_pd2_srv; zs[2] = s_pd2_srv;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 1, 3, zs);
    if (np > 0) {
        pool_emit(pbuf, np, pc, s_pd_uvx, s_pd_uvy);
        if (n > 0)
            flow_state();                                               /* the flow shaders and constants back */
    }
    if (n > 0)
        flow_emit(buf, n, pc, s_pd_uvx, s_pd_uvy);
    {
        ID3D11ShaderResourceView *none[5] = { NULL, NULL, NULL, NULL, NULL };
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 5, none);
    }
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_RSSetState(s_ctx, NULL);
    bind_forget();
    s_fl_pass_ran = 1;
    if (GetTickCount() - lastlog > 3000u) {
        lastlog = GetTickCount();
        fprintf(stderr, "[FLOWPASS] end marker: %d patches, %d pools, target %ux%u\n", n, np, (unsigned)W, (unsigned)H);
    }
}

/* Fallback at present time (over the finished picture, HUD included): only when flow_pass did not run this frame. */
static void flow_draw(const D3D11_VIEWPORT *frame)
{
    (void)frame;
    s_fl_pass_ran = 0;
    if (blood_flow_any() || blood_pool_any())
        s_pd_seen = 1;          /* the depth copies are made only while something wants them. No present-time draw: it would paint over the HUD and the menus; a frame without blood is better */
}

static void puff_draw(const D3D11_VIEWPORT *frame)
{
    BloodPuffDraw buf[240];
    float pc[24];
    int n, i, rgb[3], zok;
    D3D11_VIEWPORT vp;

    int in_mist = 0;

    if (frame->Height < 16.0f)
        return;
    if (!s_mist_state && game_blood_style_get() == 3)
        mist_init();                         /* before the first hit: the 37 MB atlas upload must not land in a fight */
    n = blood_puff_collect(buf, 240, frame->Width / frame->Height);
    if (n <= 0 || !puff_init())
        return;
    s_pd_seen = 1;
    zok = pd_bind(frame, pc);
    rgb[0] = 150; rgb[1] = 12; rgb[2] = 12;
    game_blood_stain_rgb(rgb);
    pc[4] = (float)rgb[0] / 255.0f; pc[5] = (float)rgb[1] / 255.0f; pc[6] = (float)rgb[2] / 255.0f;
    pc[7] = game_blood_style_get() == 3 ? 1.0f : 0.0f;       /* 1 = the smoky look */
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_pf_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_pf_cb);
    for (i = 0; i < n; i++) {
        float side = buf[i].r * (buf[i].kind > 3.9f ? 1.0f : buf[i].stretch) * 2.0f * frame->Height;     /* the square covers the long axis (a mist cloud's stretch slot carries its wound x) */
        if (side < 3.0f)
            continue;
        if (buf[i].kind > 3.9f) {            /* a blood mist cloud: the footage atlas (psmist), mirrored by dx */
            if (s_mist_state <= 0)
                continue;
            if (!in_mist) {
                ID3D11DeviceContext_PSSetShader(s_ctx, s_mist_ps, NULL, 0);
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_mist_srv);
                ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
                in_mist = 1;
            }
            vp.Width = side;
            vp.Height = side;
            vp.TopLeftX = frame->TopLeftX + frame->Width * buf[i].x - side * 0.5f;
            vp.TopLeftY = frame->TopLeftY + frame->Height * buf[i].y - side * 0.5f;
            pc[0] = buf[i].age; pc[1] = buf[i].seed; pc[2] = buf[i].alpha; pc[3] = buf[i].kind;
            pc[8] = buf[i].dx; pc[9] = buf[i].dy; pc[10] = buf[i].stretch; pc[11] = side;   /* pd = the wound's y, the turn, the wound's x + 2 */
            pc[18] = buf[i].depth; pc[19] = zok ? buf[i].rm : 0.0f;
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pf_cb, 0, NULL, pc, 0, 0);
            ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
            ID3D11DeviceContext_Draw(s_ctx, 3, 0);
            continue;
        }
        if (in_mist) {                       /* back to the procedural puff shader */
            ID3D11ShaderResourceView *nosrv = NULL;
            ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
            ID3D11DeviceContext_PSSetShader(s_ctx, s_pf_ps, NULL, 0);
            in_mist = 0;
        }
        vp.Width = side;
        vp.Height = side;
        vp.TopLeftX = frame->TopLeftX + frame->Width * buf[i].x - side * 0.5f;
        vp.TopLeftY = frame->TopLeftY + frame->Height * buf[i].y - side * 0.5f;
        pc[0] = buf[i].age; pc[1] = buf[i].seed; pc[2] = buf[i].alpha; pc[3] = buf[i].kind;
        pc[8] = buf[i].dx; pc[9] = buf[i].dy; pc[10] = buf[i].stretch < 1.0f ? 1.0f : buf[i].stretch; pc[11] = side;
        pc[18] = buf[i].depth; pc[19] = zok ? buf[i].rm : 0.0f;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pf_cb, 0, NULL, pc, 0, 0);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    }
    if (in_mist) {
        ID3D11ShaderResourceView *nosrv = NULL;
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    }
    pd_unbind(zok);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* SMOKE GRENADE clouds (mygame smoke.c): big soft grey puffs, one billboard each, far first, with the cheap shader psgas. */
typedef struct { float x, y, r, age, seed, alpha, kind, dx, dy, stretch, rm, depth; } SmokeDraw;
extern int smoke_collect_puffs(SmokeDraw *out, int max, float aspect);
extern int snow_collect(SmokeDraw *out, int max, float height);
extern int winter_print_collect(SmokeDraw *,int);
static void smoke_puff_draw(const D3D11_VIEWPORT *frame,int prints);
static void winter_print_late(void)
{
    static uint32_t done;
    GpuSurf *s=s_ao_s;
    if(!ground_snow_on() || done==s_frame || !s || !s->used || !s->rtv ||
       s->tex!=s_ao_key_tex || SC_W(s->d.width)!=s_pd_w || SC_H(s->d.height)!=s_pd_h ||
       !s_env_srv || !blit_init()) return;
    D3D11_VIEWPORT vp={0,0,(float)s_pd_w,(float)s_pd_h,0,1};
    done=s_frame;
    smoke_puff_draw(&vp,1);
}
static void smoke_puff_draw(const D3D11_VIEWPORT *frame,int prints)
{
    SmokeDraw buf[FI_MAX];
    float pc[24];
    int n, i, zok;
    D3D11_VIEWPORT vp;

    if (frame->Height < 16.0f)
        return;
    n = prints ? 0 : smoke_collect_puffs(buf, FI_MAX, frame->Width / frame->Height);
    int total = prints ? winter_print_collect(buf,FI_MAX) : n + snow_collect(buf+n, FI_MAX-n, frame->Height);
    if (total <= 0 || !puff_init() || !s_gas_ps)
        return;
    if(prints){
        if(!fi_init())return;
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx,1,&s_ao_s->rtv,NULL);
        ID3D11DeviceContext_RSSetState(s_ctx,NULL);
        ID3D11DeviceContext_OMSetDepthStencilState(s_ctx,NULL,0);
        ID3D11DeviceContext_IASetInputLayout(s_ctx,NULL);
    }
    s_pd_seen = 1;
    zok = pd_bind(frame, pc);
    pc[4] = 0.68f; pc[5] = 0.69f; pc[6] = 0.70f; pc[7] = 1.0f;       /* the smoke's grey, in the blood puffs' 3D smoke look (pspuff, smoke branch) */
    pc[8] = 1.0f; pc[9] = 0.0f; pc[10] = 1.0f;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    if ((!n || flip_init()) && fi_init()) {
        D3D11_MAPPED_SUBRESOURCE ms;
        ID3D11ShaderResourceView *nosrv1 = NULL;
        int m = 0;
        if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_fi_buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            float *dst = (float *)ms.pData;
            for (i = 0; i < (zok ? total : n) && m < FI_MAX; i++) {
                if (i >= n) {
                    float *v=dst+m++*12;
                    v[0]=buf[i].x; v[1]=buf[i].y; v[2]=buf[i].r*frame->Height; v[3]=buf[i].age;
                    v[4]=buf[i].seed; v[5]=buf[i].alpha; v[6]=buf[i].dx; v[7]=buf[i].kind;
                    v[8]=buf[i].depth; v[9]=buf[i].rm; v[10]=v[11]=0;
                    if(buf[i].kind==3) v[11]=buf[i].dy;
                    if(buf[i].kind==7){v[10]=buf[i].dy;v[11]=buf[i].stretch;}
                    if(buf[i].kind==6) v[10]=buf[i].dy;
                    if(buf[i].kind==1){v[10]=buf[i].dy;v[11]=s_sun_visibility;}
                    if(buf[i].kind==3 && g_gpu_sky>0 && s_sun_visibility>0){
                        float dir[3],rgb[3];
                        if(wr_sun_profile(s_wr_mission,dir,rgb)>0){
                            float dot=dir[0]*s_cs_R[0][2]+dir[1]*s_cs_R[1][2]+dir[2]*s_cs_R[2][2];
                            v[10]=.18f*s_sun_visibility*buf[i].alpha*fmaxf(0,dot);
                        }
                    }
                    continue;
                }
                float half = buf[i].r * 1.3f * frame->Height;       /* half the side in pixels (side = r * 2 * 1.3 * height) */
                if (half < 1.5f)
                    continue;
                dst[m * 12 + 0] = buf[i].x; dst[m * 12 + 1] = buf[i].y; dst[m * 12 + 2] = half; dst[m * 12 + 3] = buf[i].age;
                dst[m * 12 + 4] = buf[i].seed; dst[m * 12 + 5] = buf[i].alpha; dst[m * 12 + 6] = buf[i].dx; dst[m * 12 + 7] = 0.0f;
                dst[m * 12 + 8] = buf[i].depth; dst[m * 12 + 9] = zok ? buf[i].rm * 0.5f : 0.0f;
                dst[m * 12 + 10] = dst[m * 12 + 11] = 0.0f;
                m++;
            }
            ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_fi_buf, 0);
            if (m > 0) {
                pc[0] = pc[1] = pc[2] = pc[3] = 0.0f;
                pc[4] = 0.90f; pc[5] = 0.91f; pc[6] = 0.92f; pc[7] = 1.0f;
                pc[8] = frame->Width; pc[9] = frame->Height; pc[10] = 0.0f; pc[11] = 0.0f;
                vp = *frame;
                ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pf_cb, 0, NULL, pc, 0, 0);
                ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
                ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                ID3D11DeviceContext_VSSetShader(s_ctx, s_fi_vs, NULL, 0);
                ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 1, 1, &s_pf_cb);
                if(total>n && s_pd_late_ok) ID3D11DeviceContext_VSSetShaderResources(s_ctx,2,1,&s_pd2_srv);
                ID3D11DeviceContext_VSSetShaderResources(s_ctx, 3, 1, &s_fi_srv);
                static ID3D11ShaderResourceView *ice[2];
                if(total>n && !ice[0]){
                    ice[0]=sky_pic("snow_trial_1.png");
                    ice[1]=sky_pic("snow_trial_2.png");
                }
                if(total>n) ID3D11DeviceContext_PSSetShaderResources(s_ctx,4,2,ice);
                if(prints){
                    static ID3D11ShaderResourceView *sole;
                    if(!sole)sole=sky_pic("snow6_boot.png");
                    ID3D11DeviceContext_PSSetShaderResources(s_ctx,6,1,&s_env_srv);
                    ID3D11DeviceContext_PSSetShaderResources(s_ctx,7,1,&sole);
                }
                ID3D11DeviceContext_PSSetShader(s_ctx, s_fi_ps, NULL, 0);
                ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_pf_cb);
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_flip_srv);
                ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
                ID3D11DeviceContext_DrawInstanced(s_ctx, 4, (UINT)m, 0, 0);
                if(total>n){
                    ID3D11ShaderResourceView *empty[2]={NULL,NULL};
                    ID3D11DeviceContext_PSSetShaderResources(s_ctx,4,2,empty);
                    ID3D11DeviceContext_PSSetShaderResources(s_ctx,7,1,empty);
                    ID3D11DeviceContext_PSSetShaderResources(s_ctx,6,1,empty);
                }
                pd_unbind(zok);
                {   static DWORD lastlog;
                    if (n && GetTickCount() - lastlog > 5000u) {
                        lastlog = GetTickCount();
                        fprintf(stderr, "[SMOKE] draw: %d puffs, depth test %s\n", m, zok ? "ON" : "OFF (no fresh depth copy)");
                    }
                }
                if(total>n && s_pd_late_ok) ID3D11DeviceContext_VSSetShaderResources(s_ctx,2,1,&nosrv1);
                ID3D11DeviceContext_VSSetShaderResources(s_ctx, 3, 1, &nosrv1);
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv1);
                ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
                ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            }
        }
        ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
        if(prints){
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx,0,NULL,NULL);
            pd_unbind(zok);
            bind_forget();
        }
        return;
    }
    if (flip_init()) {                       /* the footage flipbook, one draw per puff (if the batch cannot be built) */
        pc[4] = 0.90f; pc[5] = 0.91f; pc[6] = 0.92f;
        ID3D11DeviceContext_PSSetShader(s_ctx, s_flip_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_flip_srv);
        ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    } else
        ID3D11DeviceContext_PSSetShader(s_ctx, s_gas_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_pf_cb);
    for (i = 0; i < n; i++) {
        float side = buf[i].r * 2.0f * 1.3f * frame->Height;      /* the smoke look fills about 0.75 of its box */
        if (side < 6.0f)
            continue;
        vp.Width = side;
        vp.Height = side;
        vp.TopLeftX = frame->TopLeftX + frame->Width * buf[i].x - side * 0.5f;
        vp.TopLeftY = frame->TopLeftY + frame->Height * buf[i].y - side * 0.5f;
        pc[0] = buf[i].age; pc[1] = buf[i].seed; pc[2] = buf[i].alpha; pc[3] = 0.0f;
        pc[8] = buf[i].dx;
        pc[11] = side;
        pc[18] = buf[i].depth; pc[19] = zok ? buf[i].rm : 0.0f;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pf_cb, 0, NULL, pc, 0, 0);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    }
    pd_unbind(zok);
    if (s_flip_state > 0) {
        ID3D11ShaderResourceView *nosrv = NULL;
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    }
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* ARMOR (mygame armor.c). Two things are drawn into the presented picture:
 *  - the ring: a grey layer over the game's green health ring (the armor left), an elliptical band cut in segments of 10 degrees like
 *    the game's own. nv2a_gpu_hud_ring is called every frame it is wanted (any thread, lock-free, gone 200 ms after the last call).
 *    cx, cy, rx, ry = centre and the radii of the middle of the band, fractions of the picture's width / height; fill 0..1 of the arc
 *    (which starts under the medkit tile at the bottom, 200 degrees clockwise from the top, and runs 320 degrees); flash 0..1 = a bright moment.
 *  - ground meshes and their spinning markers (pickup_mesh.inl), plus thrown canisters.
 * Shared constant buffer (b1): pa, pb. */
#include "pickup_draw.h"
extern int armor_collect(ArmorDraw *out, int max, float aspect);
extern int smoke_collect_icons(ArmorDraw *out, int max, float aspect);   /* mygame smoke.c: the dropped and the flying smoke canisters */
static volatile LONG s_ar_v[6];         /* cx, cy, rx, ry, fill, flash, all x 100000 */
static volatile DWORD s_ar_until;
static ID3D11PixelShader *s_ar_ps_ring, *s_ar_ps_pick, *s_ar_ps_smk, *s_ar_ps_tex;
extern int smoke_icon_pixels(const float *axis, float roll, unsigned char *out);   /* mygame smoke.c: the canister model rasterised into 96x96 RGBA */
#define AR_TEX_N 96
#define AR_TEX_MAX 8
static ID3D11Texture2D *s_ar_tex[AR_TEX_MAX];
static ID3D11ShaderResourceView *s_ar_srv[AR_TEX_MAX];
static int s_ar_tex_state;              /* 0 not tried, 1 up, -1 failed */
static ID3D11Buffer *s_ar_cb;
static int s_ar_state;
static volatile int s_ar_smk_seen;      /* smoke canisters were drawn last frame: the present copies the world's depth for them */

void nv2a_gpu_hud_ring(float cx, float cy, float rx, float ry, float fill, float flash)
{
    if (fill < 0.0f) fill = 0.0f;
    if (fill > 1.0f) fill = 1.0f;
    if (flash < 0.0f) flash = 0.0f;
    if (flash > 1.0f) flash = 1.0f;
    s_ar_v[0] = (LONG)(cx * 100000.0f);
    s_ar_v[1] = (LONG)(cy * 100000.0f);
    s_ar_v[2] = (LONG)(rx * 100000.0f);
    s_ar_v[3] = (LONG)(ry * 100000.0f);
    s_ar_v[4] = (LONG)(fill * 100000.0f + 0.5f);
    s_ar_v[5] = (LONG)(flash * 100000.0f + 0.5f);
    s_ar_until = GetTickCount() + 200;
}

static const char k_ar_hlsl[] =
    "cbuffer P : register(b1) { float4 pa; float4 pb; float4 pc; float4 pe; float4 pf; float4 pg; };\n"      /* pc.xy = depth and size (m) for the canister's depth test; pe, pf, pg = the depth part, as in the puff shaders. ring: pa = box width px, box height px, fill, flash; pb = box extent, alpha. pick: pa = alpha, time, spin, side px */
    "Texture2D<float> zt : register(t1);\n"
    "Texture2D<float> zl : register(t2);\n"
    "float zdep(float2 pos, float dep, float rad, float real)\n"          /* the smoke puffs' test; dep = the depth lowered by a margin for the world, real = the true depth for the weapon test */
    "{\n"
    "    if (rad <= 0.0) return 1.0;\n"
    "    float2 t = clamp((pos - pe.xy) * pe.zw, float2(0.0, 0.0), pg.xy);\n"
    "    float e = zt.Load(int3(int2(t), 0)) - pf.x;\n"
    "    float r = 1.0;\n"
    "    if (e <= -1e-7) r = saturate((pf.y / e - dep) / (rad * 0.6) + 0.3);\n"
    "    if (pg.z > 0.5 && real >= 0.7 && zl.Load(int3(int2(t), 0)) < 0.99999) r = 0.0;\n"   /* what is drawn after the weapon pass's depth clear (gun, hands) covers it */
    "    return r;\n"
    "}\n"
    "float4 psring(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float ext = pb.x;\n"
    "    float2 q = (uv - 0.5) * 2.0 * ext;\n"                                     /* 1 = the middle of the band on both axes */
    "    float rho = length(q);\n"
    "    float aa = 2.0 * ext / max(0.5 * (pa.x + pa.y), 1.0);\n"                  /* one pixel in these units */
    "    float inb = saturate((rho - 0.92) / aa + 0.5) * saturate((1.08 - rho) / aa + 0.5);\n"
    "    inb *= q.y > 0.6 ? saturate((abs(q.x) - 0.63) / aa + 0.5) : 1.0;\n"    /* the medkit tile sits over the bottom of the ring: nothing there */
    "    float ang = degrees(atan2(q.x, -q.y));\n"
    "    ang = ang < 0.0 ? ang + 360.0 : ang;\n"
    "    float pos = ang - 200.0;\n"
    "    pos = pos < 0.0 ? pos + 360.0 : pos;\n"
    "    float aad = max(degrees(aa / max(rho, 0.3)), 0.05);\n"
    "    float span = 320.0 * pa.z;\n"
    "    float fil = saturate((span - pos) / aad + 0.5) * saturate((320.0 - pos) / aad + 0.5);\n"
    "    float sf = frac(pos / 10.0);\n"
    "    float sd = min(sf, 1.0 - sf) * 10.0;\n"
    "    float seg = saturate((sd - 0.3) / aad + 0.5);\n"                          /* the dark gaps between the segments */
    "    float t = saturate((rho - 0.92) / 0.16);\n"
    "    float bev = 0.5 + 0.5 * sin(t * 3.14159);\n"                              /* a round bevel: bright in the middle of the band */
    "    float3 col = float3(0.60, 0.63, 0.67) * (0.50 + 0.62 * bev);\n"
    "    col += float3(0.10, 0.10, 0.11) * (1.0 - t) * seg;\n"
    "    col = lerp(col, float3(1.0, 1.0, 1.0), pa.w * 0.55);\n"
    "    return float4(saturate(col), inb * fil * seg * pb.y);\n"
    "}\n"
    "float4 pspick(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    q.y = -q.y;\n"
    "    float pulse = 0.5 + 0.5 * sin(pa.y * 3.0);\n"
    "    float halo = exp(-dot(q, q) * 5.0) * (0.30 + 0.20 * pulse);\n"            /* a soft cool glow, like the medkit's */
    "    float2 s = q / 0.62;\n"
    "    float sp = max(abs(pa.z), 0.16);\n"                                       /* the shield turns about its vertical axis */
    "    s.x /= sp;\n"
    "    float k = (0.15 - s.y) / 1.10;\n"
    "    float hw = s.y > 0.15 ? 0.78 : 0.78 * pow(saturate(1.0 - k * k), 0.65);\n"
    "    float top = 0.80 - 0.10 * s.x * s.x;\n"
    "    float d = max(abs(s.x) - hw, max(s.y - top, -0.95 - s.y));\n"
    "    float aa = max(fwidth(d), 0.002);\n"
    "    float inside = saturate(0.5 - d / aa);\n"
    "    float rimm = smoothstep(-0.17, -0.12, d);\n"                              /* the steel rim */
    "    float facet = smoothstep(-0.05, 0.05, s.x * (pa.z < 0.0 ? -1.0 : 1.0));\n"   /* two faces: one lit, one dark */
    "    float3 body = lerp(float3(0.36, 0.39, 0.44), float3(0.64, 0.68, 0.74), saturate(0.5 + 0.35 * s.y));\n"
    "    body *= lerp(1.14, 0.74, facet);\n"
    "    float3 rim = float3(0.88, 0.91, 0.95) * (0.82 + 0.18 * s.y);\n"
    "    float3 col = lerp(body, rim, rimm);\n"
    "    float sweep = frac(pa.y * 0.30) * 3.2 - 1.6;\n"                           /* a glint that crosses the shield now and then */
    "    float gl = exp(-pow((s.x * sp + s.y * 0.55 - sweep) * 5.0, 2.0)) * 0.45;\n"
    "    col += gl * float3(1.0, 1.0, 1.0);\n"
    "    col *= lerp(0.30, 1.0, saturate(-d / 0.035));\n"                          /* a dark outline for contrast */
    "    float3 hc = float3(0.62, 0.78, 1.0);\n"
    "    float a = inside + (1.0 - inside) * halo;\n"
    "    float3 rgb = (col * inside + hc * (1.0 - inside) * halo) / max(a, 0.0001);\n"
    "    return float4(saturate(rgb), saturate(a) * pa.x * zdep(p.xy, pc.x, pc.y, pc.z));\n"
    "}\n"
    /* the smoke canister (mygame smoke.c): a grey cylinder with an orange band, a dark cap with a pin ring, and for a lying one a pale glow and a
     * wisp of smoke that keeps rising from it. pa = alpha, time, spin (-1..1, shifts the highlight), side px; pb.x = 1 for one in the air (no glow, no wisp) */
    "float4 pssmk(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    q.y = -q.y;\n"
    "    float fly = pb.x;\n"
    "    float pulse = 0.5 + 0.5 * sin(pa.y * 3.0);\n"
    "    float halo = (1.0 - fly) * exp(-dot(q, q) * 5.0) * (0.20 + 0.14 * pulse);\n"
    "    float2 s = q - float2(0.0, -0.18);\n"                                     /* the body's centre sits a little low: the cap and the wisp go above */
    "    float2 dd = abs(s) - float2(0.20, 0.36);\n"
    "    float d = length(max(dd, 0.0)) + min(max(dd.x, dd.y), 0.0) - 0.10;\n"      /* a rounded box: half 0.30 x 0.46 */
    "    float aa = max(fwidth(d), 0.002);\n"
    "    float inside = saturate(0.5 - d / aa);\n"
    "    float nx = clamp(s.x / 0.30, -1.0, 1.0);\n"
    "    float lit = 0.58 + 0.42 * (1.0 - abs(nx - 0.45 * pa.z));\n"                /* a round body: a highlight that slides with the spin */
    "    float3 body = float3(0.56, 0.59, 0.58) * lit;\n"
    "    float band = smoothstep(-0.22, -0.19, s.y) * (1.0 - smoothstep(0.03, 0.06, s.y));\n"
    "    body = lerp(body, float3(0.96, 0.52, 0.09) * lit, band);\n"                /* the orange band: tells it from a shield and from a frag */
    "    body *= lerp(0.30, 1.0, saturate(-d / 0.035));\n"                           /* a dark outline */
    "    float2 cs = q - float2(0.0, 0.35);\n"
    "    float2 cd = abs(cs) - float2(0.07, 0.03);\n"
    "    float dc = length(max(cd, 0.0)) + min(max(cd.x, cd.y), 0.0) - 0.04;\n"     /* the cap */
    "    float capm = saturate(0.5 - dc / max(fwidth(dc), 0.002));\n"
    "    float dr = abs(length(q - float2(0.27, 0.40)) - 0.075) - 0.022;\n"          /* the pin ring */
    "    float ringm = saturate(0.5 - dr / max(fwidth(dr), 0.002));\n"
    "    float ao = max(inside, max(capm, ringm));\n"
    "    float3 oc = body;\n"
    "    oc = lerp(oc, float3(0.24, 0.26, 0.26), capm * (1.0 - inside));\n"
    "    oc = lerp(oc, float3(0.82, 0.84, 0.86), ringm * (1.0 - inside) * (1.0 - capm));\n"
    "    float wisp = 0.0;\n"
    "    for (int k = 0; k < 3; k++) {\n"
    "        float ph = frac(pa.y * 0.32 + (float)k * 0.3333);\n"
    "        float2 wc = float2(0.05 * sin(pa.y * 1.3 + (float)k * 2.1) + 0.07 * ph, 0.50 + 0.46 * ph);\n"
    "        float wr = 0.07 + 0.15 * ph;\n"
    "        wisp += smoothstep(wr, wr * 0.2, length(q - wc)) * (1.0 - ph) * saturate(ph * 6.0);\n"
    "    }\n"
    "    wisp = saturate(wisp) * (1.0 - fly) * 0.75;\n"
    "    float ab = max(halo, wisp);\n"
    "    float3 bc = lerp(float3(0.80, 0.86, 0.92), float3(0.93, 0.93, 0.93), wisp / (wisp + halo + 0.0001));\n"
    "    float a = ao + (1.0 - ao) * ab;\n"
    "    float3 rgb = (oc * ao + bc * (1.0 - ao) * ab) / max(a, 0.0001);\n"
    "    return float4(saturate(rgb), saturate(a) * pa.x);\n"
    "}\n"
    /* the smoke canister as a real 3D object: a cylinder (grey body, orange band, dark fuze end) found by ray casting inside the billboard, along an axis given
     * in the camera's frame (x right, y up, z away). pa = alpha, time, halo (1 = a dropped one glows), side px; pb.xyz = the axis. */
    "float4 pscan(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    q.y = -q.y;\n"
    "    float3 a = normalize(pb.xyz + float3(0.0001, 0.0001, 0.0001));\n"
    "    float R = 0.36, H = 0.52;\n"
    "    float3 o = float3(q, 0.0);\n"
    "    float oa = dot(o, a);\n"
    "    float3 op = o - a * oa;\n"
    "    float3 dp = float3(0.0, 0.0, 1.0) - a * a.z;\n"
    "    float A = dot(dp, dp), B = 2.0 * dot(op, dp), C = dot(op, op) - R * R;\n"
    "    float t = 1e9;\n"
    "    float3 n = float3(0.0, 0.0, -1.0);\n"
    "    float axl = 0.0;\n"
    "    if (A > 0.00001) {\n"
    "        float disc = B * B - 4.0 * A * C;\n"
    "        if (disc >= 0.0) {\n"
    "            float z = (-B - sqrt(disc)) / (2.0 * A);\n"
    "            float ax = oa + z * a.z;\n"
    "            if (abs(ax) <= H) {\n"
    "                float3 pt = o + float3(0.0, 0.0, z);\n"
    "                t = z; n = (pt - a * ax) / R; axl = ax;\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    if (abs(a.z) > 0.0001) {\n"
    "        for (int s = -1; s <= 1; s += 2) {\n"
    "            float z = ((float)s * H - oa) / a.z;\n"
    "            float3 pt = o + float3(0.0, 0.0, z);\n"
    "            float3 rad = pt - a * ((float)s * H);\n"
    "            if (dot(rad, rad) <= R * R && z < t) { t = z; n = (float)s * a; axl = (float)s * H; }\n"
    "        }\n"
    "    }\n"
    "    float pulse = 0.5 + 0.5 * sin(pa.y * 3.0);\n"
    "    if (t > 1e8) discard;\n"
    "    float3 base = float3(0.52, 0.55, 0.54);\n"
    "    float band = smoothstep(-0.20, -0.17, axl) * (1.0 - smoothstep(0.08, 0.11, axl));\n"
    "    base = lerp(base, float3(0.96, 0.50, 0.08), band);\n"
    "    base = lerp(base, float3(0.22, 0.24, 0.24), smoothstep(0.34, 0.37, axl));\n"          /* the fuze end */
    "    base *= 1.0 - 0.35 * smoothstep(0.46, 0.52, abs(axl));\n"                              /* a rim at each end */
    "    float3 L = normalize(float3(-0.40, 0.65, -0.65));\n"
    "    float diff = saturate(dot(n, L));\n"
    "    float3 Hh = normalize(L + float3(0.0, 0.0, -1.0));\n"
    "    float spec = pow(saturate(dot(n, Hh)), 28.0) * (0.25 + 0.4 * band);\n"
    "    float3 col = base * (0.30 + 0.85 * diff) + spec;\n"
    "    col += pa.z * (.55 + .45 * base) * float3(1,.96,.82);\n"
    "    return float4(saturate(col), pa.x * zdep(p.xy, pc.x, pc.y, pc.z));\n"
    "}\n"
    /* the smoke canister from the user's model: smoke.c rasterised it into a small RGBA picture (straight alpha), here it is only shown, with the glow of a
     * dropped one behind it. pa = alpha, time, halo (1 = a dropped one glows), side px */
    "Texture2D ct : register(t0);\n"
    "SamplerState cs : register(s0);\n"
    "float4 pstex(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float zf = zdep(p.xy, pc.x, pc.y, pc.z);\n"
    "    if (zf <= 0.004) discard;\n"
    "    float4 m = ct.Sample(cs, uv);\n"
    "    float2 q = (uv - 0.5) * 2.0;\n"
    "    float pulse = 0.5 + 0.5 * sin(pa.y * 3.0);\n"
    "    float halo = pa.z * exp(-dot(q, q) * 4.0) * (0.20 + 0.14 * pulse);\n"
    "    float a = m.a + (1.0 - m.a) * halo;\n"
    "    float3 rgb = (m.rgb * m.a + float3(0.80, 0.86, 0.92) * (1.0 - m.a) * halo) / max(a, 0.0001);\n"
    "    return float4(saturate(rgb), saturate(a) * pa.x * zf);\n"
    "}\n"
#include "pickup_shader.inl"
#include "crate_shader.inl"
#include "crate_model_shader.inl"
    ;
#include "crate_model.inl"
#include "pickup_mesh.inl"

static int armor_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    HRESULT hr;
    int k;

    if (s_ar_state)
        return s_ar_state > 0;
    s_ar_state = -1;
    if (!hud_bar_init())                     /* the blend state lives there */
        return 0;
    for (k = 0; k < 4; k++) {
        hr = fxc_compile(k_ar_hlsl, sizeof k_ar_hlsl - 1, "armor", NULL, NULL, k == 3 ? "pstex" : k == 2 ? "pscan" : k ? "pspick" : "psring", "ps_4_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
        if (FAILED(hr)) {
            fprintf(stderr, "[NV2A-GPU] armor: compile failed (0x%08lX)\n%s\n", (unsigned long)hr,
                    err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
            if (err) ID3D10Blob_Release(err);
            return 0;
        }
        if (err) ID3D10Blob_Release(err);
        hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                            ID3D10Blob_GetBufferSize(code), NULL,
                                            k == 3 ? &s_ar_ps_tex : k == 2 ? &s_ar_ps_smk : k ? &s_ar_ps_pick : &s_ar_ps_ring);
        ID3D10Blob_Release(code);
        code = NULL;
        if (FAILED(hr))
            return 0;
    }
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 96;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_ar_cb)))
        return 0;
    s_ar_state = 1;
    return 1;
}

/* the canister pictures: AR_TEX_MAX dynamic AR_TEX_N x AR_TEX_N RGBA textures, one per canister on screen, refilled every frame */
static int armor_tex_init(void)
{
    int k;
    if (s_ar_tex_state)
        return s_ar_tex_state > 0;
    s_ar_tex_state = -1;
    for (k = 0; k < AR_TEX_MAX; k++) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = AR_TEX_N;
        td.Height = AR_TEX_N;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_ar_tex[k]))
            || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_ar_tex[k], NULL, &s_ar_srv[k])))
            return 0;
    }
    s_ar_tex_state = 1;
    return 1;
}

/* inside nv2a_gpu_present, after the frame blit (same state as puff_draw): the world pickups first, then the ring over the HUD */
static void case_prepare(void)
{
    ID3DBlob *code=NULL,*err=NULL;
    HRESULT hr;
    if(case_gpu || !game_crate_active())return;
    if(!armor_init() || !drop_ready()){case_gpu=-1;return;}
    hr=fxc_compile(k_ar_hlsl,sizeof k_ar_hlsl-1,"crate",NULL,NULL,"psCase","ps_4_0",
                  D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err);
    if(err){fprintf(stderr,"[CRATE] %s\n",(char*)ID3D10Blob_GetBufferPointer(err));ID3D10Blob_Release(err);}
    if(FAILED(hr)){case_gpu=-1;return;}
    hr=ID3D11Device_CreatePixelShader(s_dev,ID3D10Blob_GetBufferPointer(code),ID3D10Blob_GetBufferSize(code),NULL,&case_ps);
    ID3D10Blob_Release(code);
    if(FAILED(hr)){case_gpu=-1;return;}
    crate_model_init();
    case_photo=sky_pic("..\\crate\\lock.png");
    if(case_photo){
        ID3D11Resource *res=NULL;
        D3D11_TEXTURE2D_DESC td;
        ID3D11ShaderResourceView_GetResource(case_photo,&res);
        ID3D11Texture2D_GetDesc((ID3D11Texture2D*)res,&td);
        ID3D11Resource_Release(res);
        if(td.Width>1){case_gpu=1;return;}
    }
    case_gpu=-1;
}

#include "crate_world.inl"

static void case_overlay(const D3D11_VIEWPORT *frame)
{
    float pc[24]={0};
    ID3D11ShaderResourceView *empty=NULL;
    if(case_gpu!=1)return;
    crate_snapshot(NULL,0,pc);
    if(pc[0]<1 || (pc[0]==4 && pc[2]>1.65f))return;
    pc[4]=frame->TopLeftX;pc[5]=frame->TopLeftY;pc[6]=frame->Width;pc[7]=frame->Height;
    ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)s_ar_cb,0,NULL,pc,0,0);
    ID3D11DeviceContext_RSSetViewports(s_ctx,1,frame);
    ID3D11DeviceContext_VSSetShader(s_ctx,s_blit_vs,NULL,0);
    ID3D11DeviceContext_PSSetShader(s_ctx,case_ps,NULL,0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx,1,1,&s_ar_cb);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&case_photo);
    ID3D11DeviceContext_PSSetSamplers(s_ctx,0,1,&s_blit_smp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx,s_hb_bs,NULL,0xffffffffu);
    ID3D11DeviceContext_Draw(s_ctx,3,0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&empty);
    ID3D11DeviceContext_OMSetBlendState(s_ctx,NULL,NULL,0xffffffffu);
}

static void armor_world_draw(const D3D11_VIEWPORT *frame)
{
    ArmorDraw buf[80];
    float pc[24];
    int n, i, ntex = 0, zok;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *nosrv = NULL;

    s_ar_smk_seen = 0;
    if (frame->Height < 16.0f)
        return;
    n = armor_collect(buf, 16, frame->Width / frame->Height);
    if (n < 0)
        n = 0;
    n += smoke_collect_icons(buf + n, 16 - n, frame->Width / frame->Height);      /* the smoke canisters, drawn with the shields */
    case_prepare();
    if(case_gpu==1 && crm_state!=1)n+=crate_snapshot(buf+n,80-n,NULL);      /* only the old lid: the model is drawn inside the scene (crate_world.inl) */
    if (n <= 0 || !armor_init())
        return;
    s_ar_smk_seen = 1;                          /* the next frame copies the world's depth for the pickups' depth test */
    memset(pc, 0, sizeof pc);
    zok = s_ar_smk_seen ? pd_bind(frame, pc) : 0;     /* fills pc[12..23], binds the depth at t1, t2 */
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_ar_cb);
    /* Never draw a pickup over the scene without this frame's world depth.
     * The first visible frame requests a capture for the following frame. */
    int current = zok && s_drop_depth_valid;
    ID3D11ShaderResourceView *marks = s_drop_marks ? fx_stencil : NULL;
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,3,1,&marks);
    int meshes=current && drop_draw(frame,buf,n,pc,zok);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx,3,1,&nosrv);
    for (i = 0; i < n; i++) {
        if(buf[i].mode==4)continue;
        float side = buf[i].r * 2.0f * frame->Height;
        int smk = buf[i].mode > 0.5f;
        if (!current && buf[i].mode < 1.5f) continue;
        if (meshes && (!smk || (buf[i].mode<1.5f && drop_count))) continue;
        if (side < (buf[i].mode > 1.5f ? 14.0f : 24.0f))
            side = buf[i].mode > 1.5f ? 14.0f : 24.0f;          /* far away it stays a visible spark */
        vp.Width = side;
        vp.Height = side;
        vp.TopLeftX = frame->TopLeftX + frame->Width * buf[i].x - side * 0.5f;
        vp.TopLeftY = frame->TopLeftY + frame->Height * buf[i].y - side * 0.5f;
        {
            int tex = -1;
            if (smk && ntex < AR_TEX_MAX && s_ar_ps_tex && armor_tex_init()) {
                static unsigned char tmp[AR_TEX_N * AR_TEX_N * 4];
                float axis[3];
                D3D11_MAPPED_SUBRESOURCE ms;
                axis[0] = buf[i].ax; axis[1] = buf[i].ay; axis[2] = buf[i].az;
                if (smoke_icon_pixels(axis, buf[i].spin, tmp)
                    && SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_ar_tex[ntex], 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
                    int y;
                    for (y = 0; y < AR_TEX_N; y++)
                        memcpy((unsigned char *)ms.pData + (size_t)y * ms.RowPitch, tmp + y * AR_TEX_N * 4, AR_TEX_N * 4);
                    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_ar_tex[ntex], 0);
                    tex = ntex++;
                }
            }
            ID3D11DeviceContext_PSSetShader(s_ctx, tex >= 0 ? s_ar_ps_tex : smk ? s_ar_ps_smk : s_ar_ps_pick, NULL, 0);
            if (tex >= 0)
                ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_ar_srv[tex]);
            pc[0] = buf[i].alpha; pc[1] = buf[i].phase; pc[2] = buf[i].spin; pc[3] = side;
            pc[4] = buf[i].ax; pc[5] = buf[i].ay; pc[6] = buf[i].az; pc[7] = 0.0f;
            if (smk)
                pc[2] = buf[i].mode > 1.5f || !g_pickup_glint ? 0.0f : pickup_pulse();
            pc[8] = pc[9] = pc[10] = 0.0f;
            if (zok) {       /* depth test against the world: the canister is tested as if it were nearer by a margin that grows with distance, so the ground it lies on (nearer in the lower pixels) does not cut it */
                pc[8] = buf[i].dep - (0.3f + buf[i].dep * 0.08f);
                if (pc[8] < 0.05f)
                    pc[8] = 0.05f;
                pc[9] = 0.3f + buf[i].dep * 0.03f;
                pc[10] = buf[i].dep;
            }
        }
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_ar_cb, 0, NULL, pc, 0, 0);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    }
    if (ntex)
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    pd_unbind(zok);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

static void armor_ring_draw(const D3D11_VIEWPORT *frame)
{
    D3D11_VIEWPORT vp;
    float pc[24] = { 0 }, rx, ry, cx, cy, ext = 1.14f;

    if ((int)(s_ar_until - GetTickCount()) <= 0 || frame->Height < 16.0f || !armor_init())
        return;
    cx = frame->TopLeftX + frame->Width * (float)s_ar_v[0] * 0.00001f;
    cy = frame->TopLeftY + frame->Height * (float)s_ar_v[1] * 0.00001f;
    rx = frame->Width * (float)s_ar_v[2] * 0.00001f;
    ry = frame->Height * (float)s_ar_v[3] * 0.00001f;
    if (rx < 8.0f || ry < 8.0f)
        return;
    vp.TopLeftX = cx - rx * ext;
    vp.TopLeftY = cy - ry * ext;
    vp.Width = rx * ext * 2.0f;
    vp.Height = ry * ext * 2.0f;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    pc[0] = vp.Width; pc[1] = vp.Height; pc[2] = (float)s_ar_v[4] * 0.00001f; pc[3] = (float)s_ar_v[5] * 0.00001f;
    pc[4] = ext; pc[5] = 0.86f; pc[6] = pc[7] = 0.0f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_ar_cb, 0, NULL, pc, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ar_ps_ring, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_ar_cb);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* HEAL ANIMATION sprites (mygame heal_anim.c): a few textured, rotated, scaled pieces from one atlas (mods\recomp\heal\heal_atlas.png) drawn over the picture
 * like the armor ring. The game side hands over NvSprite items every frame; each is one draw whose viewport is the bounding box of the turned sprite and
 * whose pixel shader maps every pixel back into the atlas (so edges are as sharp as the picture allows, no geometry). Premultiplied alpha. */
#define SP_MAX 12
extern uint32_t *heal_atlas_load(uint32_t *w, uint32_t *h);
static NvSprite s_sp_it[SP_MAX];
static int s_sp_n;
static volatile LONG s_sp_lock;
static volatile DWORD s_sp_until;
static volatile LONG s_sp_want;                 /* the atlas is wanted (n = -1 or an item list came) */
static volatile LONG s_sp_ready;                /* 1 loaded, -1 missing */
static ID3D11Texture2D *s_sp_tex;
static ID3D11ShaderResourceView *s_sp_srv;
static ID3D11PixelShader *s_sp_ps;
static ID3D11Buffer *s_sp_cb;
static ID3D11BlendState *s_sp_bs;
static int s_sp_aw, s_sp_ah;

void nv2a_gpu_hud_sprites(const NvSprite *it, int n)
{
    if (n < 0) {
        s_sp_want = 1;
        return;
    }
    if (n > SP_MAX)
        n = SP_MAX;
    while (InterlockedCompareExchange(&s_sp_lock, 1, 0) != 0)
        ;
    if (n > 0)
        memcpy(s_sp_it, it, (size_t)n * sizeof(NvSprite));
    s_sp_n = n;
    InterlockedExchange(&s_sp_lock, 0);
    if (n > 0) {
        s_sp_want = 1;
        s_sp_until = GetTickCount() + 200;
    } else {
        s_sp_until = 0;
    }
}

int nv2a_gpu_hud_sprites_ready(void) { return (int)s_sp_ready; }

static const char k_sp_hlsl[] =
    "cbuffer P : register(b1) { float4 pa; float4 pb; float4 pc; float4 pd; };\n"     /* pa = atlas x, y, w, h of the sprite; pb = pivot x, y, place x, y (px); pc = the inverse turn / scale (c/sx, s/sx, -s/sy, c/sy); pd = alpha, reveal, atlas w, h */
    "Texture2D at : register(t0);\n"
    "SamplerState as_ : register(s0);\n"
    "float4 pssp(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float2 d = p.xy - pb.zw;\n"
    "    float u = pb.x + pc.x * d.x + pc.y * d.y;\n"
    "    float v = pb.y + pc.z * d.x + pc.w * d.y;\n"
    "    if (u < 0.0 || v < 0.0 || u > pa.z || v > pa.w) discard;\n"
    "    float rv = pd.y >= 0.999 ? 1.0 : saturate((pd.y * pa.z - u) / 4.0 + 0.5);\n"    /* the reveal edge, a little soft */
    "    float2 tc = (pa.xy + clamp(float2(u, v), float2(0.5, 0.5), pa.zw - 0.5)) / pd.zw;\n"
    "    float4 c = at.Sample(as_, tc);\n"
    "    return c * (pd.x * rv);\n"
    "}\n";

/* the shader, constant buffer and blend state the sprite passes share (the heal atlas and the weapon icons) */
static int sprites_common(void)
{
    static int state;                           /* 0 not tried, 1 up, -1 failed */
    ID3DBlob *code = NULL, *err = NULL;
    D3D11_BUFFER_DESC bd;
    D3D11_BLEND_DESC bl;
    HRESULT hr;

    if (state)
        return state > 0;
    state = -1;
    hr = fxc_compile(k_sp_hlsl, sizeof k_sp_hlsl - 1, "sprites", NULL, NULL, "pssp", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] sprites: compile failed (0x%08lX)\n%s\n", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_sp_ps);
    ID3D10Blob_Release(code);
    if (FAILED(hr))
        return 0;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 64;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_sp_cb)))
        return 0;
    memset(&bl, 0, sizeof bl);
    bl.RenderTarget[0].BlendEnable = TRUE;
    bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;                   /* premultiplied */
    bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bl, &s_sp_bs)))
        return 0;
    state = 1;
    return 1;
}

/* straight ARGB pixels (freed here) -> an immutable premultiplied BGRA texture + view */
static int sprites_make_tex(uint32_t *px, uint32_t w, uint32_t h, ID3D11Texture2D **tex, ID3D11ShaderResourceView **srv)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA sd;
    uint32_t i;
    HRESULT hr;

    for (i = 0; i < w * h; i++) {                /* straight ARGB -> premultiplied BGRA */
        uint32_t c = px[i], a = c >> 24;
        px[i] = (a << 24) | ((((c >> 16) & 255u) * a + 127u) / 255u << 16) | ((((c >> 8) & 255u) * a + 127u) / 255u << 8) | (((c & 255u) * a + 127u) / 255u);
    }
    memset(&td, 0, sizeof td);
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sd.pSysMem = px;
    sd.SysMemPitch = w * 4;
    sd.SysMemSlicePitch = 0;
    hr = ID3D11Device_CreateTexture2D(s_dev, &td, &sd, tex);
    free(px);
    return !(FAILED(hr) || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)*tex, NULL, srv)));
}

static int sprites_init(void)
{
    static int state;                           /* 0 not tried, 1 up, -1 failed */
    uint32_t *px;
    uint32_t w = 0, h = 0;

    if (state)
        return state > 0;
    state = -1;
    s_sp_ready = -1;
    if (!(px = heal_atlas_load(&w, &h)))
        return 0;
    if (!sprites_common() || !sprites_make_tex(px, w, h, &s_sp_tex, &s_sp_srv))
        return 0;
    s_sp_aw = (int)w;
    s_sp_ah = (int)h;
    state = 1;
    s_sp_ready = 1;
    fprintf(stderr, "[HEAL] sprite atlas %ux%u on the GPU\n",(unsigned)w, (unsigned)h);
    return 1;
}

static void sprites_draw(const D3D11_VIEWPORT *frame)
{
    NvSprite it[SP_MAX];
    int n, i;
    float k, cx;
    ID3D11ShaderResourceView *nosrv = NULL;

    if (s_sp_want && !s_sp_ready)
        sprites_init();                          /* once; a missing atlas turns the feature off (ready = -1) */
    if ((int)(s_sp_until - GetTickCount()) <= 0 || s_sp_ready <= 0 || frame->Height < 16.0f)
        return;
    while (InterlockedCompareExchange(&s_sp_lock, 1, 0) != 0)
        ;
    n = s_sp_n;
    if (n > 0)
        memcpy(it, s_sp_it, (size_t)n * sizeof(NvSprite));
    InterlockedExchange(&s_sp_lock, 0);
    if (n <= 0)
        return;
    k = frame->Height / 1080.0f;                 /* the 1920 x 1080 reference fits the picture's height and sits in its middle */
    cx = frame->TopLeftX + frame->Width * 0.5f;
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_sp_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_sp_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_sp_cb);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_sp_srv);
    for (i = 0; i < n; i++) {
        const NvSprite *q = &it[i];
        float c = cosf(q->rot), s = sinf(q->rot), sx = q->sx * k, sy = q->sy * k, X = cx + (q->x - 960.0f) * k, Y = frame->TopLeftY + q->y * k;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, cb[16];
        int j;
        D3D11_VIEWPORT vp;
        if (q->a <= 0.002f || q->rv <= 0.0f || sx <= 0.0f || sy <= 0.0f)
            continue;
        for (j = 0; j < 4; j++) {                /* the turned rectangle's bounding box in picture pixels */
            float lx = ((j & 1) ? q->aw : 0.0f) - q->px, ly = ((j & 2) ? q->ah : 0.0f) - q->py;
            float wx = X + c * (sx * lx) - s * (sy * ly), wy = Y + s * (sx * lx) + c * (sy * ly);
            if (wx < x0) x0 = wx;
            if (wx > x1) x1 = wx;
            if (wy < y0) y0 = wy;
            if (wy > y1) y1 = wy;
        }
        {   /* keep to the picture */
            float fx0 = frame->TopLeftX, fy0 = frame->TopLeftY, fx1 = fx0 + frame->Width, fy1 = fy0 + frame->Height;
            if (x0 < fx0) x0 = fx0;
            if (y0 < fy0) y0 = fy0;
            if (x1 > fx1) x1 = fx1;
            if (y1 > fy1) y1 = fy1;
        }
        if (x1 - x0 < 1.0f || y1 - y0 < 1.0f)
            continue;
        vp.TopLeftX = floorf(x0);
        vp.TopLeftY = floorf(y0);
        vp.Width = ceilf(x1) - vp.TopLeftX;
        vp.Height = ceilf(y1) - vp.TopLeftY;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        cb[0] = q->ax; cb[1] = q->ay; cb[2] = q->aw; cb[3] = q->ah;
        cb[4] = q->px; cb[5] = q->py; cb[6] = X; cb[7] = Y;
        cb[8] = c / sx; cb[9] = s / sx; cb[10] = -s / sy; cb[11] = c / sy;       /* the inverse of (turn, then scale) on a pixel offset */
        cb[12] = q->a > 1.0f ? 1.0f : q->a; cb[13] = q->rv; cb[14] = (float)s_sp_aw; cb[15] = (float)s_sp_ah;
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_sp_cb, 0, NULL, cb, 0, 0);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    }
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* WEAPON ICON (mygame weapon_icon.c): the picture of the gun lying on the ground, drawn where the game's own "pick up / swap" icon sits. One cell of
 * mods\recomp\hud\weapon_icons.png (a grid of WI_COLS x n cells of WI_CW x WI_CH), centred at (cx, cy) as fractions of the picture, h = its height as a fraction
 * of the picture's height. The game side calls it every frame the icon is wanted (any thread); it is gone 150 ms after the last call. cell < 0 clears. */
#define WI_CW 256
#define WI_CH 96
#define WI_COLS 4
extern uint32_t *wpn_atlas_load(uint32_t *w, uint32_t *h);
static volatile LONG s_wi_cell = -1;
static volatile LONG s_wi_v[4];                  /* cx, cy, h (x 100000), alpha (x 1000) */
static volatile DWORD s_wi_until;
static ID3D11Texture2D *s_wi_tex;
static ID3D11ShaderResourceView *s_wi_srv;
static int s_wi_aw, s_wi_ah, s_wi_state;         /* state: 0 not tried, 1 up, -1 failed / no picture */

void nv2a_gpu_hud_wpnicon(int cell, float cx, float cy, float h, float alpha)
{
    if (cell < 0) {
        s_wi_until = 0;
        return;
    }
    s_wi_v[0] = (LONG)(cx * 100000.0f);
    s_wi_v[1] = (LONG)(cy * 100000.0f);
    s_wi_v[2] = (LONG)(h * 100000.0f);
    s_wi_v[3] = (LONG)(alpha * 1000.0f);
    s_wi_cell = cell;
    s_wi_until = GetTickCount() + 150;
}

static void wpnicon_draw(const D3D11_VIEWPORT *frame)
{
    ID3D11ShaderResourceView *nosrv = NULL;
    D3D11_VIEWPORT vp;
    float cb[16], hp, scale, wp, cxp, cyp, x0, y0, x1, y1, al;
    LONG cell = s_wi_cell;

    if (cell < 0 || (int)(s_wi_until - GetTickCount()) <= 0 || frame->Height < 16.0f)
        return;
    if (!s_wi_state) {
        uint32_t w = 0, h = 0, *px;
        s_wi_state = -1;
        if ((px = wpn_atlas_load(&w, &h)) && sprites_common() && sprites_make_tex(px, w, h, &s_wi_tex, &s_wi_srv)) {
            s_wi_aw = (int)w;
            s_wi_ah = (int)h;
            s_wi_state = 1;
            fprintf(stderr, "[WPNICON] atlas %ux%u on the GPU\n",(unsigned)w, (unsigned)h);
        }
    }
    if (s_wi_state <= 0)
        return;
    if ((cell / WI_COLS + 1) * WI_CH > s_wi_ah)
        return;
    hp = frame->Height * (float)s_wi_v[2] * 0.00001f;
    al = (float)s_wi_v[3] * 0.001f;
    if (hp < 8.0f || al <= 0.002f)
        return;
    scale = hp / (float)WI_CH;
    wp = (float)WI_CW * scale;
    cxp = frame->TopLeftX + frame->Width * (float)s_wi_v[0] * 0.00001f;
    cyp = frame->TopLeftY + frame->Height * (float)s_wi_v[1] * 0.00001f;
    x0 = floorf(cxp - wp * 0.5f);
    y0 = floorf(cyp - hp * 0.5f);
    x1 = ceilf(cxp + wp * 0.5f);
    y1 = ceilf(cyp + hp * 0.5f);
    if (x0 < frame->TopLeftX) x0 = frame->TopLeftX;
    if (y0 < frame->TopLeftY) y0 = frame->TopLeftY;
    if (x1 > frame->TopLeftX + frame->Width) x1 = frame->TopLeftX + frame->Width;
    if (y1 > frame->TopLeftY + frame->Height) y1 = frame->TopLeftY + frame->Height;
    if (x1 - x0 < 1.0f || y1 - y0 < 1.0f)
        return;
    vp.TopLeftX = x0;
    vp.TopLeftY = y0;
    vp.Width = x1 - x0;
    vp.Height = y1 - y0;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    cb[0] = (float)((cell % WI_COLS) * WI_CW); cb[1] = (float)((cell / WI_COLS) * WI_CH); cb[2] = (float)WI_CW; cb[3] = (float)WI_CH;
    cb[4] = WI_CW * 0.5f; cb[5] = WI_CH * 0.5f; cb[6] = cxp; cb[7] = cyp;
    cb[8] = 1.0f / scale; cb[9] = 0.0f; cb[10] = 0.0f; cb[11] = 1.0f / scale;
    cb[12] = al > 1.0f ? 1.0f : al; cb[13] = 1.0f; cb[14] = (float)s_wi_aw; cb[15] = (float)s_wi_ah;
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_sp_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_sp_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_sp_cb);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_wi_srv);
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_sp_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* Hit marker drawn into the presented frame: an X of four short diagonal strokes around the picture's centre, white for a
 * hit and red for a kill. The game side calls nv2a_gpu_hud_hitmark(kind) once per hit (any thread; lock-free); the present
 * thread draws it for HM_MS, popping in and fading out. It shares the bar's blend state and constant buffer. */
#define HM_MS 320
static volatile LONG s_hm_kind;          /* 0 none, 1 white (hit), 2 red (kill) */
static volatile DWORD s_hm_t0;
static ID3D11PixelShader *s_hm_ps;
static int s_hm_state;                   /* 0 not tried, 1 up, -1 failed */

static volatile float s_hm_cy = 0.5f;    /* the X's centre height in the picture (0 top .. 1 bottom); co-op split screen: 0.25 / 0.75 */

static volatile float s_hm_cx;           /* offset from the middle in screen heights: the leaned barrel's aim point (recomp_manual.c game_autolean_crosshair) */

void nv2a_gpu_hud_hitmark(int kind)
{
    s_hm_cx = 0.0f;
    s_hm_cy = 0.5f;
    s_hm_t0 = GetTickCount();
    s_hm_kind = kind == 2 ? 2 : 1;
}

void nv2a_gpu_hud_hitmark_at(int kind, float cy)
{
    nv2a_gpu_hud_hitmark(kind);
    s_hm_cy = cy;
}

void nv2a_gpu_hud_hitmark_xy(int kind, float dx, float cy)
{
    nv2a_gpu_hud_hitmark(kind);
    s_hm_cx = dx;
    s_hm_cy = cy;
}

static const char k_hm_hlsl[] =
    "cbuffer P : register(b1) { float4 pb; };\n"        /* size in pixels, stroke half-width in pixels, kind (1 white, 2 red), alpha */
    "float4 psx(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float2 q = abs(uv - 0.5) * 2.0;\n"                                         /* one quadrant, 0..1 each way */
    "    float t = (q.x + q.y) * 0.70710678;\n"                                      /* distance along the diagonal */
    "    float2 c = clamp(t, 0.30, 0.92) * float2(0.70710678, 0.70710678);\n"       /* stroke runs from 0.30 to 0.92 */
    "    float d = length(q - c) * pb.x * 0.5;\n"                                    /* pixels from the stroke's centre line */
    "    float core = saturate(pb.y + 0.5 - d);\n"
    "    float glow = saturate(1.0 - (d - pb.y) / (pb.y * 2.2 + 1.0)) * 0.30;\n"
    "    float3 col = pb.z > 1.5 ? float3(0.95, 0.10, 0.08) : float3(1.0, 1.0, 1.0);\n"
    "    float a = saturate(core + glow * (1.0 - core)) * pb.w;\n"
    "    return float4(lerp(float3(0.0, 0.0, 0.0), col, saturate(core + 0.55)), a);\n"
    "}\n";

/* A chosen hit marker STYLE (mygame hm_style.c): a picture for the hit (kind 1) and one for the kill (kind 2), drawn instead of the X. */
extern int game_hmstyle_version(void);
extern uint32_t *game_hmstyle_take(int kind, int *w, int *h);   /* malloc'ed straight ARGB or NULL (= the drawn X) */
extern float game_hmstyle_opacity(void);
extern float game_hmstyle_size(void);                           /* the marker's side as a share of the picture height for a style picture */
static ID3D11ShaderResourceView *s_hm_srv[3];
static ID3D11PixelShader *s_hm_tps;
static int s_hm_ver = -1, s_hm_tstate;                           /* tstate: 0 not tried, 1 up, -1 failed */
static const char k_hm_thlsl[] =
    "cbuffer P : register(b1) { float4 pb; };\n"
    "Texture2D mt : register(t0);\n"
    "SamplerState ms : register(s0);\n"
    "float4 pst(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float4 c = mt.Sample(ms, uv);\n"
    "    return float4(c.rgb, c.a * pb.w);\n"
    "}\n";

static void hm_style_refresh(void)
{
    int v = game_hmstyle_version(), k;
    if (v == s_hm_ver)
        return;
    s_hm_ver = v;
    for (k = 1; k <= 2; k++) {
        int w = 0, h = 0;
        uint32_t *px;
        D3D11_TEXTURE2D_DESC td;
        D3D11_SUBRESOURCE_DATA sd;
        ID3D11Texture2D *tex = NULL;
        if (s_hm_srv[k]) {
            ID3D11ShaderResourceView_Release(s_hm_srv[k]);
            s_hm_srv[k] = NULL;
        }
        px = game_hmstyle_take(k, &w, &h);
        if (!px)
            continue;
        memset(&td, 0, sizeof td);
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        sd.pSysMem = px;
        sd.SysMemPitch = (UINT)w * 4;
        sd.SysMemSlicePitch = 0;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, &sd, &tex))) {
            ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &s_hm_srv[k]);
            ID3D11Texture2D_Release(tex);
        }
        free(px);
    }
    if (!s_hm_tstate) {
        ID3DBlob *code = NULL, *err = NULL;
        s_hm_tstate = -1;
        if (SUCCEEDED(fxc_compile(k_hm_thlsl, sizeof k_hm_thlsl - 1, "hud_mark_tex", NULL, NULL, "pst", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
            if (SUCCEEDED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_hm_tps)))
                s_hm_tstate = 1;
            ID3D10Blob_Release(code);
        }
        if (err) ID3D10Blob_Release(err);
    }
}

static int hud_mark_init(void)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr;

    if (s_hm_state)
        return s_hm_state > 0;
    s_hm_state = -1;
    if (!hud_bar_init())                     /* the blend state and the constant buffer live there */
        return 0;
    hr = fxc_compile(k_hm_hlsl, sizeof k_hm_hlsl - 1, "hud_mark", NULL, NULL, "psx", "ps_4_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[NV2A-GPU] hit marker: compile failed (0x%08lX)\n%s\n", (unsigned long)hr,
                err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        if (err) ID3D10Blob_Release(err);
        return 0;
    }
    if (err) ID3D10Blob_Release(err);
    hr = ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                        ID3D10Blob_GetBufferSize(code), NULL, &s_hm_ps);
    ID3D10Blob_Release(code);
    if (FAILED(hr))
        return 0;
    s_hm_state = 1;
    return 1;
}

static void hud_mark_draw(const D3D11_VIEWPORT *frame)
{
    D3D11_VIEWPORT vp;
    float pb[4], side, age, a, pop;
    LONG kind = s_hm_kind;
    ID3D11ShaderResourceView *tex, *nosrv = NULL;

    if (!kind)
        return;
    age = (float)(int)(GetTickCount() - s_hm_t0);
    if (age < 0.0f || age >= (float)HM_MS) {
        s_hm_kind = 0;
        return;
    }
    if (!hud_mark_init())
        return;
    pop = age < 70.0f ? 1.0f + 0.25f * (1.0f - age / 70.0f) : 1.0f;                 /* a quick pop-in */
    a = age < 190.0f ? 1.0f : 1.0f - (age - 190.0f) / ((float)HM_MS - 190.0f);        /* then a fade */
    hm_style_refresh();
    a *= game_hmstyle_opacity();
    tex = (kind == 2 && s_hm_srv[2]) ? s_hm_srv[2] : s_hm_srv[1] ? s_hm_srv[1] : NULL;
    if (s_hm_tstate <= 0)
        tex = NULL;
    side = (float)(int)(frame->Height * (tex ? game_hmstyle_size() : 0.058f) * pop + 0.5f);
    if (side < 12.0f)
        return;
    vp.TopLeftX = (float)(int)(frame->TopLeftX + frame->Width * 0.5f + frame->Height * s_hm_cx - side * 0.5f + 0.5f);
    vp.TopLeftY = (float)(int)(frame->TopLeftY + frame->Height * s_hm_cy - side * 0.5f + 0.5f);
    vp.Width = side;
    vp.Height = side;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    pb[0] = side;
    pb[1] = side * 0.030f > 1.0f ? side * 0.030f : 1.0f;
    pb[2] = (float)kind;
    pb[3] = a;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_hb_cb, 0, NULL, pb, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    if (tex) {
        ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(s_ctx, s_hm_tps, NULL, 0);
        ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &tex);
    } else {
        ID3D11DeviceContext_PSSetShader(s_ctx, s_hm_ps, NULL, 0);
    }
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_hb_cb);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    if (tex)
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* CROSSHAIR STYLE (mygame xh_style.c): the player's own crosshair, a white picture (mods\recomp\screenfx\crosshair) tinted and drawn at the centre,
 * with a round dot in its middle. The game side calls nv2a_gpu_hud_crosshair(cy) every frame it should show (any thread); it is gone 200 ms
 * after the last call. Everything else (picture, size, colours, opacity) is read from xh_style.c by the present thread. */
extern int game_xhstyle_version(void);
extern uint32_t *game_xhstyle_take(int *w, int *h);              /* malloc'ed straight ARGB, or NULL = no style (the game's own) */
extern void game_xhstyle_params(float *side, float *line_rgba, float *dot_rgba, float *dot_r);   /* side / dot radius as a share of the picture height */
static volatile DWORD s_xh_until;
static volatile float s_xh_cy = 0.5f;
static int s_xh_ver = -1, s_xh_state;                            /* state: 0 not tried, 1 up, -1 failed */
static ID3D11ShaderResourceView *s_xh_srv;
static ID3D11PixelShader *s_xh_ps;
static ID3D11Buffer *s_xh_cb;

static volatile float s_xh_cx = 0.0f;
static volatile int s_xh_split;
void nv2a_gpu_hud_crosshair_split(void)
{
    s_xh_split = 1;
    s_xh_until = GetTickCount() + 200;
}

void nv2a_gpu_hud_crosshair(float cx, float cy)
{
    s_xh_split = 0;
    s_xh_cx = cx;
    s_xh_cy = cy;
    s_xh_until = GetTickCount() + 200;
}

static const char k_xh_hlsl[] =
    "cbuffer P : register(b1) { float4 lc; float4 dc; float4 pp; };\n"      /* line colour + alpha, dot colour + alpha, (side px, dot radius px, texel, 0) */
    "Texture2D mt : register(t0);\n"
    "SamplerState ms : register(s0);\n"
    "float4 psc(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
    "{\n"
    "    float a = mt.Sample(ms, uv).a;\n"
    "    float2 o = float2(pp.z, 0.0);\n"
    "    float ol = max(max(mt.Sample(ms, uv + o).a, mt.Sample(ms, uv - o).a), max(mt.Sample(ms, uv + o.yx).a, mt.Sample(ms, uv - o.yx).a));\n"
    "    float la = a * lc.a;\n"
    "    float r = length((uv - 0.5) * pp.x);\n"
    "    float da = saturate(pp.y + 0.5 - r) * dc.a;\n"
    "    float dol = saturate(pp.y + 1.5 - r) * dc.a * 0.6;\n"                  /* a dark rim so the dot and lines read on bright walls */
    "    float sh = max(ol * lc.a, dol) * 0.6;\n"
    "    float3 c = float3(0.0, 0.0, 0.0);\n"
    "    float oa = sh;\n"
    "    c = (c * oa * 0.0 + lc.rgb * la + c * (1.0 - la) * oa) / max(la + oa * (1.0 - la), 0.0001);\n"
    "    oa = la + oa * (1.0 - la);\n"
    "    float3 c2 = (c * oa * (1.0 - da) + dc.rgb * da) / max(oa * (1.0 - da) + da, 0.0001);\n"
    "    return float4(c2, oa * (1.0 - da) + da);\n"
    "}\n";

static void xh_refresh(void)
{
    int v = game_xhstyle_version();
    int w = 0, h = 0;
    uint32_t *px;
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA sd;
    ID3D11Texture2D *tex = NULL;
    if (v == s_xh_ver)
        return;
    s_xh_ver = v;
    if (s_xh_srv) {
        ID3D11ShaderResourceView_Release(s_xh_srv);
        s_xh_srv = NULL;
    }
    px = game_xhstyle_take(&w, &h);
    if (px) {
        memset(&td, 0, sizeof td);
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        sd.pSysMem = px;
        sd.SysMemPitch = (UINT)w * 4;
        sd.SysMemSlicePitch = 0;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev, &td, &sd, &tex))) {
            ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, NULL, &s_xh_srv);
            ID3D11Texture2D_Release(tex);
        }
        free(px);
    }
    if (!s_xh_state) {
        ID3DBlob *code = NULL, *err = NULL;
        D3D11_BUFFER_DESC bd;
        s_xh_state = -1;
        if (SUCCEEDED(fxc_compile(k_xh_hlsl, sizeof k_xh_hlsl - 1, "hud_crosshair", NULL, NULL, "psc", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
            if (SUCCEEDED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &s_xh_ps))) {
                memset(&bd, 0, sizeof bd);
                bd.ByteWidth = 48;
                bd.Usage = D3D11_USAGE_DEFAULT;
                bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                if (SUCCEEDED(ID3D11Device_CreateBuffer(s_dev, &bd, NULL, &s_xh_cb)))
                    s_xh_state = 1;
            }
            ID3D10Blob_Release(code);
        } else {
            fprintf(stderr, "[NV2A-GPU] crosshair: compile failed\n%s\n", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        }
        if (err) ID3D10Blob_Release(err);
    }
}

static void hud_crosshair_draw(const D3D11_VIEWPORT *frame, float cx, float cy)
{
    D3D11_VIEWPORT vp;
    float cb[12], side, lc[4], dc[4], dr;
    ID3D11ShaderResourceView *nosrv = NULL;

    if ((int)(s_xh_until - GetTickCount()) <= 0)
        return;
    if (!hud_bar_init())                     /* the blend state lives there */
        return;
    xh_refresh();
    if (s_xh_state <= 0 || !s_xh_srv)
        return;
    game_xhstyle_params(&side, lc, dc, &dr);
    side = (float)(int)(frame->Height * side + 0.5f);
    if (side < 8.0f)
        return;
    vp.TopLeftX = (float)(int)(frame->TopLeftX + frame->Width * 0.5f + frame->Height * cx - side * 0.5f + 0.5f);   /* cx = offset from the middle in screen heights */
    vp.TopLeftY = (float)(int)(frame->TopLeftY + frame->Height * cy - side * 0.5f + 0.5f);
    vp.Width = side;
    vp.Height = side;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    cb[0] = lc[0]; cb[1] = lc[1]; cb[2] = lc[2]; cb[3] = lc[3];
    cb[4] = dc[0]; cb[5] = dc[1]; cb[6] = dc[2]; cb[7] = dc[3];
    cb[8] = side; cb[9] = dr * frame->Height; cb[10] = 1.2f / side; cb[11] = 0.0f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_xh_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_xh_ps, NULL, 0);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_xh_srv);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_xh_cb);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &nosrv);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* DEAD EYE marks (mygame dead_eye.c): up to 12 small red X's, each at a picture position (0..1, x right, y down), drawn with the hit
 * marker's shader (kind 2 = red). The game side calls nv2a_gpu_hud_marks every frame they are wanted (any thread); they are gone 200 ms
 * after the last call, n = 0 clears at once. */
#define DM_MAX 12
static float s_dm_xy[DM_MAX * 2];
static volatile LONG s_dm_n;
static volatile DWORD s_dm_t0;

void nv2a_gpu_hud_marks(int n, const float *xy)
{
    int i;
    if (n <= 0 || !xy) {
        s_dm_n = 0;
        return;
    }
    if (n > DM_MAX)
        n = DM_MAX;
    for (i = 0; i < n * 2; i++)
        s_dm_xy[i] = xy[i];
    s_dm_t0 = GetTickCount();
    s_dm_n = n;
}

static void hud_marks_draw(const D3D11_VIEWPORT *frame)
{
    D3D11_VIEWPORT vp;
    float pb[4], side;
    LONG n = s_dm_n;
    int i;

    if (n <= 0)
        return;
    if ((int)(GetTickCount() - s_dm_t0) > 200) {
        s_dm_n = 0;
        return;
    }
    if (!hud_mark_init())
        return;
    side = (float)(int)(frame->Height * 0.035f + 0.5f);
    if (side < 10.0f)
        return;
    pb[0] = side;
    pb[1] = side * 0.045f > 1.0f ? side * 0.045f : 1.0f;
    pb[2] = 2.0f;
    pb[3] = 1.0f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_hb_cb, 0, NULL, pb, 0, 0);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_hm_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_hb_cb);
    vp.Width = side;
    vp.Height = side;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    for (i = 0; i < n && i < DM_MAX; i++) {
        vp.TopLeftX = (float)(int)(frame->TopLeftX + frame->Width * s_dm_xy[i * 2] - side * 0.5f + 0.5f);
        vp.TopLeftY = (float)(int)(frame->TopLeftY + frame->Height * s_dm_xy[i * 2 + 1] - side * 0.5f + 0.5f);
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    }
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

/* ---- a page the game side painted, drawn into the presented picture ----------
 * The Recomp Settings screen used to be a top-most window over the game. The game side now paints it into a BGRA
 * bitmap (GDI, mygame/src/recomp_settings.c) and hands that bitmap here; the present thread puts it over the whole
 * picture, so the page is part of the frame: it takes the letterbox, it is in F12 screenshots, and no window lies over
 * the game. Call it as often as wanted (it keeps the page alive 300 ms); 'changed' says the pixels are new. A NULL
 * bitmap closes the page at once. */
/* ---- a copy of the picture for the game side --------------------------------
 * The fifth line of the Options screen is painted by the game side over the game's own menu, so it has to
 * know where the menu's selection band is: it asks for the picture, finds the band in it, and copies the
 * line under the list (band and all) for its own line. One copy per key press in that screen, taken by the
 * present thread before its own page goes over the picture. */
static volatile LONG s_grab_req;         /* 1 = asked for */
static volatile LONG s_grab_busy;        /* a copy is in progress */
static uint8_t *s_grab_px;
static int s_grab_w, s_grab_h, s_grab_seq, s_grab_seen;

void nv2a_gpu_grab(void)
{
    InterlockedExchange(&s_grab_req, 1);
}

/* the game side: 1 when a copy it has not read yet is there (dst holds w * h * 4 bytes) */
int nv2a_gpu_grab_read(void *dst, int cap, int *w, int *h)
{
    int n;

    if (!s_grab_px || s_grab_seq == s_grab_seen || !dst)
        return 0;
    if (InterlockedCompareExchange(&s_grab_busy, 1, 0))
        return 0;
    n = s_grab_w * s_grab_h * 4;
    if (n > cap) {
        InterlockedExchange(&s_grab_busy, 0);
        return 0;
    }
    memcpy(dst, s_grab_px, (size_t)n);
    if (w) *w = s_grab_w;
    if (h) *h = s_grab_h;
    s_grab_seen = s_grab_seq;
    InterlockedExchange(&s_grab_busy, 0);
    return 1;
}

static void grab_take(void)
{
    ID3D11Texture2D *bb = NULL, *st = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    uint8_t *px;
    UINT y;

    if (!s_grab_req)
        return;
    if (!s_sc || FAILED(IDXGISwapChain1_GetBuffer(s_sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) {
        InterlockedExchange(&s_grab_req, 0);
        return;
    }
    ID3D11Texture2D_GetDesc(bb, &d);
    if (d.Format != DXGI_FORMAT_B8G8R8A8_UNORM || !d.Width || !d.Height) {
        ID3D11Texture2D_Release(bb);
        InterlockedExchange(&s_grab_req, 0);
        return;
    }
    while (InterlockedCompareExchange(&s_grab_busy, 1, 0))     /* the game side is copying the last one */
        ;
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &st))) {
        ID3D11Texture2D_Release(bb);
        InterlockedExchange(&s_grab_req, 0);
        InterlockedExchange(&s_grab_busy, 0);
        return;
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
    ID3D11Texture2D_Release(bb);
    px = (uint8_t *)realloc(s_grab_px, (size_t)d.Width * d.Height * 4);
    if (px)
        s_grab_px = px;
    if (!s_grab_px || FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        ID3D11Texture2D_Release(st);
        InterlockedExchange(&s_grab_req, 0);
        InterlockedExchange(&s_grab_busy, 0);
        return;
    }
    for (y = 0; y < d.Height; y++)
        memcpy(s_grab_px + (size_t)y * d.Width * 4, (const uint8_t *)m.pData + (size_t)y * m.RowPitch,
               (size_t)d.Width * 4);
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)st, 0);
    ID3D11Texture2D_Release(st);
    s_grab_w = (int)d.Width;
    s_grab_h = (int)d.Height;
    s_grab_seq++;
    InterlockedExchange(&s_grab_req, 0);
    InterlockedExchange(&s_grab_busy, 0);
}

static uint8_t *s_pg_px;
static int s_pg_w, s_pg_h;
static volatile LONG s_pg_lock;          /* a copy is in progress (game side or present) */
static volatile LONG s_pg_fresh;         /* the page's pixels are new: the texture needs them */
static volatile LONG s_pg_until;         /* tick of the last call: the page goes 300 ms after it */
static volatile LONG s_pg_alpha;         /* x 1000 */
static ID3D11Texture2D *s_pg_tex;
static ID3D11ShaderResourceView *s_pg_srv;
static int s_pg_texw, s_pg_texh;
static ID3D11PixelShader *s_pg_ps;
static int s_pg_state;                   /* 0 not tried, 1 up, -1 failed */

void nv2a_gpu_hud_bitmap(const void *bgra, int w, int h, float alpha, int changed)
{
    if (!bgra || w < 8 || h < 8) {
        s_pg_until = 0;
        return;
    }
    if (changed) {
        LONG k;
        while ((k = InterlockedCompareExchange(&s_pg_lock, 1, 0)) != 0)   /* the present is reading the old pixels */
            ;
        if (w != s_pg_w || h != s_pg_h) {                                  /* the picture changed size */
            uint8_t *n = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
            if (n) {
                free(s_pg_px);
                s_pg_px = n;
                s_pg_w = w;
                s_pg_h = h;
            }
        }
        if (s_pg_px && w == s_pg_w && h == s_pg_h) {
            memcpy(s_pg_px, bgra, (size_t)w * (size_t)h * 4);
            s_pg_fresh = 1;
        }
        InterlockedExchange(&s_pg_lock, 0);
    }
    {
        float a = alpha < 0.0f ? -alpha : alpha;
        a = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
        s_pg_alpha = (LONG)(a * 1000.0f + 0.5f) * (alpha < 0.0f ? -1 : 1);   /* negative: per pixel */
    }
    s_pg_until = (LONG)GetTickCount() + 300;
}

static int pg_init(void)
{
    ID3DBlob *b;

    if (s_pg_state)
        return s_pg_state > 0;
    s_pg_state = -1;
    if (!blit_init() || !hud_bar_init())      /* the vertex shader / constant buffer and the alpha blend state */
        return 0;
    if (!(b = compile_blit("psbm", "ps_4_0")))
        return 0;
    if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(b),
                                              ID3D10Blob_GetBufferSize(b), NULL, &s_pg_ps))) {
        ID3D10Blob_Release(b);
        return 0;
    }
    ID3D10Blob_Release(b);
    s_pg_state = 1;
    return 1;
}

/* Rasterize each label once. Reuse the page shader's straight-alpha blend. */
static ID3D11ShaderResourceView *coop_label_texture(int id)
{
    static const WCHAR *const labels[]={L"Player 1",L"Player 2"};
    int W=256,H=64;
    static ID3D11ShaderResourceView *cache[2];
    if (cache[id]) return cache[id];
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return NULL;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth=W; bi.bmiHeader.biHeight=-H;
    bi.bmiHeader.biPlanes=1; bi.bmiHeader.biBitCount=32;
    void *bits=NULL;
    HBITMAP bm=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&bits,NULL,0);
    HFONT font=CreateFontW(-48,0,0,0,FW_BOLD,0,0,0,DEFAULT_CHARSET,0,0,ANTIALIASED_QUALITY,0,L"Segoe UI");
    if (bm && font && bits) {
        HGDIOBJ old=SelectObject(dc,bm), prior=SelectObject(dc,font);
        RECT r={0,0,W,H};
        memset(bits,0,W*H*4);
        SetTextColor(dc,RGB(255,255,255));
        SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,labels[id],-1,&r,DT_SINGLELINE|DT_CENTER|DT_VCENTER);
        GdiFlush();
        uint32_t *px=(uint32_t*)bits;
        for (int i=W*H-1;i>=0;--i) {
            unsigned ink=px[i]&255u;
            unsigned shade=i>=3*W+2 ? (px[i-3*W-2]&255u)*160/255 : 0;
            unsigned alpha=ink+(255-ink)*shade/255;
            px[i]=(alpha<<24) | (alpha ? 0x10101u*(ink*255/alpha) : 0);
        }
        D3D11_TEXTURE2D_DESC td={0};
        td.Width=W; td.Height=H; td.ArraySize=td.MipLevels=td.SampleDesc.Count=1;
        td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        td.Usage=D3D11_USAGE_IMMUTABLE; td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init={bits,W*4,0};
        ID3D11Texture2D *tex=NULL;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(s_dev,&td,&init,&tex))) {
            ID3D11Device_CreateShaderResourceView(s_dev,(ID3D11Resource*)tex,NULL,&cache[id]);
            ID3D11Texture2D_Release(tex);
        }
        SelectObject(dc,prior); SelectObject(dc,old);
    }
    if (font) DeleteObject(font);
    if (bm) DeleteObject(bm);
    DeleteDC(dc);
    return cache[id];
}

#include "crate_prompt.inl"

static void coop_labels_draw(const D3D11_VIEWPORT *frame)
{
    extern int nv2a_coop_tag(int,float*,float*);
    for (int id=0;id<2;++id) {
        float x,y,cb[4]={1,1,-1,1};
        if (!nv2a_coop_tag(id,&x,&y) || !pg_init()) continue;
        D3D11_VIEWPORT v=*frame;
        float half=frame->Height*0.5f;
        v.Height=fmaxf(18.f,frame->Height*0.023f);
        v.Width=v.Height*4;
        v.TopLeftX=frame->TopLeftX+x*frame->Width-v.Width*0.5f;
        v.TopLeftY=frame->TopLeftY+(id?0:half)+fmaxf(0,y*half-v.Height);
        ID3D11ShaderResourceView *srv=coop_label_texture(id), *none=NULL;
        if (!srv) continue;
        ID3D11DeviceContext_UpdateSubresource(s_ctx,(ID3D11Resource*)s_blit_cb,0,NULL,cb,0,0);
        ID3D11DeviceContext_RSSetViewports(s_ctx,1,&v);
        ID3D11DeviceContext_OMSetBlendState(s_ctx,s_hb_bs,NULL,0xFFFFFFFFu);
        ID3D11DeviceContext_PSSetShader(s_ctx,s_pg_ps,NULL,0);
        ID3D11DeviceContext_PSSetConstantBuffers(s_ctx,0,1,&s_blit_cb);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&srv);
        ID3D11DeviceContext_PSSetSamplers(s_ctx,0,1,&s_blit_smp);
        ID3D11DeviceContext_Draw(s_ctx,3,0);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx,0,1,&none);
        ID3D11DeviceContext_OMSetBlendState(s_ctx,NULL,NULL,0xFFFFFFFFu);
        ID3D11DeviceContext_RSSetViewports(s_ctx,1,frame);
    }
}

static void hud_page_draw(const D3D11_VIEWPORT *frame)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11ShaderResourceView *none = NULL;
    float cb[4];

    if ((int)(s_pg_until - (LONG)GetTickCount()) <= 0 || !s_pg_px)
        return;
    if (!pg_init())
        return;
    if (s_pg_fresh) {
        LONG k, w = s_pg_w, h = s_pg_h;
        if (s_pg_tex && (s_pg_texw != w || s_pg_texh != h)) {   /* the picture changed size: a new texture */
            ID3D11ShaderResourceView_Release(s_pg_srv);
            s_pg_srv = NULL;
            ID3D11Texture2D_Release(s_pg_tex);
            s_pg_tex = NULL;
        }
        if (!s_pg_tex) {
            memset(&td, 0, sizeof td);
            td.Width = (UINT)w;
            td.Height = (UINT)h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &td, NULL, &s_pg_tex)))
                return;
            if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s_pg_tex, NULL, &s_pg_srv))) {
                ID3D11Texture2D_Release(s_pg_tex);
                s_pg_tex = NULL;
                return;
            }
            s_pg_texw = w;
            s_pg_texh = h;
        }
        while ((k = InterlockedCompareExchange(&s_pg_lock, 1, 0)) != 0)   /* the game side is writing them */
            ;
        if (s_pg_px && w == s_pg_w && h == s_pg_h) {
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_pg_tex, 0, NULL, s_pg_px,
                                                  (UINT)w * 4, 0);
            s_pg_fresh = 0;
        }
        InterlockedExchange(&s_pg_lock, 0);
    }
    if (!s_pg_srv)
        return;
    cb[0] = 1.0f;
    cb[1] = 1.0f;
    cb[2] = s_pg_alpha < 0 ? -1.0f : 0.0f;          /* a page of pieces: take its alpha per pixel */
    cb[3] = (float)(s_pg_alpha < 0 ? -s_pg_alpha : s_pg_alpha) * 0.001f;
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_blit_cb, 0, NULL, cb, 0, 0);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, frame);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, s_hb_bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_pg_ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s_pg_srv);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
}

int nv2a_gpu_present(uint32_t va, uint32_t logical_w, uint32_t logical_h,
                     float aa_sx, float aa_sy, void *hwnd_)
{
    HWND hwnd = (HWND)hwnd_;
    GpuSurf *s = NULL;
    RECT r;
    UINT cw, ch;
    int i;

    /* Keep the last online frame visible while the guest unwinds its
     * offline menu stack. No intermediate splitscreen page is presented. */
    if (g_online_return) return 1;
    if (s_on <= 0 || !hwnd || !logical_w || !logical_h || !s_present_state)
        return 0;
    va &= 0x0FFFFFFFu;
    for (i = 0; i < GPU_SURFS; i++) {
        GpuSurf *c = &s_surf[i];
        if (c->used && !c->d.swizzled && surf_lo(&c->d) == va
            && (!s || c->d.height > s->d.height))
            s = c;
    }
    if (!s)
        return 0;
    if (s_present_state < 0) {
        s_present_state = present_init(hwnd);
        if (!s_present_state)
            return 0;
    }
    if (s->stale)
        surf_upload(s);         /* the CPU drew it last: the GPU copy follows */
    if (!s->srv && FAILED(ID3D11Device_CreateShaderResourceView(
                               s_dev, (ID3D11Resource *)s->tex, NULL, &s->srv)))
        return 0;

    GetClientRect(hwnd, &r);
    cw = (UINT)(r.right - r.left);
    ch = (UINT)(r.bottom - r.top);
    if (!cw || !ch)
        return 1;                               /* minimised: nothing to show */
    if (cw != s_sc_w || ch != s_sc_h || !s_sc_rtv) {
        ID3D11Texture2D *bb = NULL;
        if (s_sc_rtv) {
            ID3D11RenderTargetView_Release(s_sc_rtv);
            s_sc_rtv = NULL;
        }
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
        bind_forget();
        ID3D11DeviceContext_Flush(s_ctx);
        if (FAILED(IDXGISwapChain1_ResizeBuffers(s_sc, 0, cw, ch,
                                                 DXGI_FORMAT_UNKNOWN, 0))
            || FAILED(IDXGISwapChain1_GetBuffer(s_sc, 0, &IID_ID3D11Texture2D,
                                                (void **)&bb)))
            return 0;
        if (FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)bb,
                                                       NULL, &s_sc_rtv))) {
            ID3D11Texture2D_Release(bb);
            return 0;
        }
        ID3D11Texture2D_Release(bb);
        s_sc_w = cw;
        s_sc_h = ch;
    }
    {
        /* The frame letterboxed into the client area, as the window thread
         * drew it; the part of the surface the frame covers is its logical
         * size times the anti-aliasing scale. */
        static const float black[4] = { 0, 0, 0, 1 };
        D3D11_VIEWPORT vp;
        float uv[4];
        UINT w, h;
        ID3D11ShaderResourceView *none = NULL;

        /* RECOMP_WIDESCREEN=1: the title draws 16:9 squeezed into the
         * frame, so it is shown 16:9. */
        static int wide = -1;
        float asp;
        if (wide < 0) {
            const char *e = getenv("RECOMP_WIDESCREEN");
            wide = e && e[0] == '1';
        }
        asp = wide ? 16.0f / 9.0f : (float)logical_w / (float)logical_h;
        recomp_wide_client(cw, ch);
        asp = recomp_present_aspect(asp);
        if ((float)cw <= (float)ch * asp) {
            w = cw;
            h = (UINT)((float)cw / asp + 0.5f);
        } else {
            h = ch;
            w = (UINT)((float)ch * asp + 0.5f);
        }
        uv[0] = logical_w * aa_sx / (float)s->d.width;
        uv[1] = logical_h * aa_sy / (float)s->d.height;
        uv[2] = uv[3] = 0.0f;
        if (uv[0] > 1.0f) uv[0] = 1.0f;
        if (uv[1] > 1.0f) uv[1] = 1.0f;
        gp_set(GP_GUNENV);
        wpn_env_capture(s->srv, uv, 0);
        gp_set(GP_FXAA);
        ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_blit_cb,
                                              0, NULL, uv, 0, 0);
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_sc_rtv, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_sc_rtv, black);
        vp.TopLeftX = (float)((cw - w) / 2);
        vp.TopLeftY = (float)((ch - h) / 2);
        vp.Width = (float)w;
        vp.Height = (float)h;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
        ID3D11DeviceContext_RSSetState(s_ctx, NULL);
        ID3D11DeviceContext_OMSetBlendState(s_ctx, NULL, NULL, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, NULL, 0);
        ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(s_ctx, s_blit_vs, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
        ID3D11DeviceContext_PSSetShader(s_ctx, g_gpu_fxaa && s_fxaa_ps ? s_fxaa_ps : s_blit_ps, NULL, 0);
        ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 1, &s_blit_cb);
        if (s_grade_cb) {
            int gm = g_gpu_gamma, ct = g_gpu_contrast, br = g_gpu_brightness, sa = g_gpu_saturation;
            float gd[FX_CB_FLOATS]={0};
            gm = gm < 0 ? 0 : gm > 100 ? 100 : gm;
            ct = ct < 0 ? 0 : ct > 100 ? 100 : ct;
            br = br < 0 ? 0 : br > 100 ? 100 : br;
            sa = sa < 0 ? 0 : sa > 100 ? 100 : sa;
            gd[0] = 0.5f + (float)ct / 100.0f;
            gd[1] = (float)(br - 50) / 200.0f;
            gd[2] = powf(2.0f, (float)(50 - gm) / 50.0f);      /* the exponent (1/gamma): below 1 lifts the midtones, so a higher value is brighter */
            gd[3] = (gm != 50 || ct != 50 || br != 50 || sa != 50) ? 1.0f : 0.0f;
            gd[4] = (float)sa / 50.0f;
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_grade_cb, 0, NULL, gd, 0, 0);
            ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_grade_cb);
        }
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &s->srv);
        ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 1, &s_blit_smp);
        ID3D11DeviceContext_Draw(s_ctx, 3, 0);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
        if (s_grade_cb) {
            ID3D11Buffer *nocb = NULL;
            ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &nocb);
        }
        s_pd_uvx = uv[0];
        s_pd_uvy = uv[1];
        s_pd_seen = 0;
        gp_set(GP_PUFF);
        flow_draw(&vp);
        smoke_puff_draw(&vp,0);
        puff_draw(&vp);
        gp_set(GP_HUD2);
        armor_world_draw(&vp);     /* before the reset: the pickups use the same late (weapon) plane as the puffs */
        s_pd_on = s_pd_seen || s_ar_smk_seen;
        s_drop_depth_valid = s_drop_marks = 0;
        s_pd_mid = 0;
        s_pd_late_ok = 0;
        sprites_draw(&vp);         /* the heal animation: a view model, under the HUD */
        wpnicon_draw(&vp);         /* the gun on the ground, in place of the game's pickup icon */
        if (!g_recomp_hud_hidden) {
            armor_ring_draw(&vp);
            coop_labels_draw(&vp);
            hud_bar_draw(&vp);
        }
        hud_mark_draw(&vp);        /* the hit marker stays in every HUD mode */
        if (s_xh_split) {
            /* Native split uses rows 0..238 and 241..479, with two divider rows. */
            D3D11_VIEWPORT half = vp;
            half.Height = vp.Height * (239.0f / 480.0f);
            hud_crosshair_draw(&half, 0.0f, 0.5f);
            half.TopLeftY = vp.TopLeftY + vp.Height - half.Height;
            hud_crosshair_draw(&half, 0.0f, 0.5f);
        } else
            hud_crosshair_draw(&vp, s_xh_cx, s_xh_cy);
        hud_marks_draw(&vp);
        case_overlay(&vp);
        crate_prompt_draw(&vp);
        grab_take();            /* before the page: the copy holds the game's picture, not the page */
        hud_page_draw(&vp);
        ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
        bind_forget();
    }
    if (InterlockedExchange(&g_screenshot_request, 0))
        shot_take(s_sc);
    {
        double pt0 = now_ms();
        HRESULT phr;
        gp_set(GP_PRESENT);                     /* ReShade draws its effects inside this call */
        phr = IDXGISwapChain1_Present(s_sc, 0, 0);
        gp_set(GP_AFTER);
        s_present_ns += (uint64_t)((now_ms() - pt0) * 1e6);
        if (FAILED(phr)) {      /* a driver reset or a lost GPU after a long session looks like a silent close: say so, once */
            static int said;
            if (!said) {
                said = 1;
                fprintf(stderr, "[DXGI] Present failed 0x%08lX; device removed reason 0x%08lX\n", (unsigned long)phr,
                        (unsigned long)ID3D11Device_GetDeviceRemovedReason(s_dev));
                fflush(stderr);
            }
        }
    }
    return 1;
}

#else   /* !_WIN32: no D3D11, the software rasteriser draws everything */

int  nv2a_gpu_enabled(void) { return 0; }
void nv2a_gpu_draw(const Nv2aGpuState *st, const Nv2aGpuVertex *v, uint32_t n)
{ (void)st; (void)v; (void)n; }
void nv2a_gpu_clear(const Nv2aGpuSurface *s, uint32_t z, uint32_t f, uint32_t c,
                    float d, uint32_t st, uint32_t x, uint32_t y, uint32_t w,
                    uint32_t h)
{ (void)s; (void)z; (void)f; (void)c; (void)d; (void)st; (void)x; (void)y; (void)w; (void)h; }
void nv2a_gpu_sync_range(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; }
void nv2a_gpu_cpu_write(uint32_t va, uint32_t bytes, int after)
{ (void)va; (void)bytes; (void)after; }
uint32_t nv2a_gpu_zpass_collect(void) { return 0; }
void nv2a_gpu_frame(void) {}
int  nv2a_gpu_shader_preload_get(void) { return 0; }
void nv2a_gpu_shader_preload_set(int m) { (void)m; }
void nv2a_gpu_weapon_get_tan(float *h, float *v) { *h = *v = 0.0f; }
void nv2a_gpu_weapon_config(int level) { (void)level; }
void nv2a_gpu_weapon_scene(const char *level) { (void)level; }
void nv2a_gpu_lamp_probe(const char *name,float (*cast)(const float *,const float *)) { (void)name;(void)cast; }
int nv2a_gpu_sun_direction(const char *name,float *dir) { (void)name;(void)dir;return 0; }
void nv2a_gpu_flash_event(const float *origin,int local) { (void)origin; (void)local; }
int  nv2a_gpu_weapon_level(void) { return 0; }
void nv2a_gpu_weapon_dirt_config(int kind, int level) { (void)kind; (void)level; }
int  nv2a_gpu_weapon_dirt_level(int kind) { (void)kind; return 0; }
int  nv2a_gpu_weapon_active(void) { return 0; }
int  nv2a_gpu_chrain_on(void) { return 0; }
void nv2a_gpu_weapon_view(float h, float v) { (void)h; (void)v; }
void nv2a_gpu_world_view(float h, float v) { (void)h; (void)v; }
void nv2a_gpu_parallax_config(int level) { (void)level; }
void nv2a_gpu_ao_config(int level) { (void)level; }
int  nv2a_gpu_ao_level(void) { return 0; }
int  nv2a_gpu_filter_active(void) { return 0; }
void nv2a_gpu_filter_pass(void) {}
int  nv2a_gpu_pd_on(void) { return 0; }
void nv2a_gpu_pd_late(void) {}
void nv2a_gpu_ao_proj(const float *m) { (void)m; }
void nv2a_gpu_ao_pass(void) {}
void nv2a_gpu_cs_cam(const float *m) { (void)m; }
void nv2a_gpu_cs_pos(const float *eye, const float *t) { (void)eye; (void)t; }
void nv2a_gpu_xl_anchor(const float *pos) { (void)pos; }
void nv2a_gpu_xl_add(const float *pos, float r, float g, float b, float radius, float life, float peak) { (void)pos; (void)r; (void)g; (void)b; (void)radius; (void)life; (void)peak; }
int  nv2a_gpu_xl_active(void) { return 0; }
int  nv2a_gpu_wet_on(void) { return 0; }
uint32_t nv2a_gpu_world_view_age(void) { return 999999u; }
int  nv2a_gpu_parallax_level(void) { return 0; }
int  nv2a_gpu_pbr_need(void) { return 0; }
void tree_level_opened(void) { }
void nv2a_gpu_weapon_trigger(int k, float s) { (void)k; (void)s; }
void nv2a_gpu_weapon_rain(float s) { (void)s; }
int  nv2a_gpu_weapon_lens_get(void) { return 0; }
void nv2a_gpu_weapon_lens_set(int on) { (void)on; }
void nv2a_gpu_weapon_clean(void) {}
void nv2a_gpu_weapon_blood_color(float r, float g, float b) { (void)r; (void)g; (void)b; }
void nv2a_gpu_weapon_offset(float x, float y) { (void)x; (void)y; }
void nv2a_gpu_weapon_aim(float f) { (void)f; }
int nv2a_gpu_present(uint32_t va, uint32_t lw, uint32_t lh, float sx, float sy,
                     void *hwnd)
{ (void)va; (void)lw; (void)lh; (void)sx; (void)sy; (void)hwnd; return 0; }
void nv2a_gpu_present_stop(void) {}
void nv2a_gpu_hud_bar(float x, float y, float h, float aspect, float fill)
{ (void)x; (void)y; (void)h; (void)aspect; (void)fill; }
void nv2a_gpu_hud_hitmark(int kind) { (void)kind; }
void recomp_wide_select(int mode) { (void)mode; }
void nv2a_gpu_hud_hitmark_at(int kind, float cy) { (void)kind; (void)cy; }
void nv2a_gpu_hud_crosshair(float cx, float cy) { (void)cx; (void)cy; }
void nv2a_gpu_hud_crosshair_split(void) {}
void nv2a_gpu_hud_hitmark_xy(int kind, float dx, float cy) { (void)kind; (void)dx; (void)cy; }
void nv2a_gpu_hud_sprites(const NvSprite *it, int n) { (void)it; (void)n; }
int  nv2a_gpu_hud_sprites_ready(void) { return -1; }
void nv2a_gpu_hud_wpnicon(int cell, float cx, float cy, float h, float alpha) { (void)cell; (void)cx; (void)cy; (void)h; (void)alpha; }
void nv2a_gpu_hud_marks(int n, const float *xy) { (void)n; (void)xy; }
void nv2a_gpu_hud_ring(float cx, float cy, float rx, float ry, float fill, float flash)
{ (void)cx; (void)cy; (void)rx; (void)ry; (void)fill; (void)flash; }
void nv2a_gpu_hud_bitmap(const void *bgra, int w, int h, float alpha, int changed)
{ (void)bgra; (void)w; (void)h; (void)alpha; (void)changed; }
void nv2a_gpu_grab(void) {}
int  nv2a_gpu_grab_read(void *dst, int cap, int *w, int *h)
{ (void)dst; (void)cap; (void)w; (void)h; return 0; }
float recomp_wide_target(void) { return 0.0f; }
void recomp_wide_frame(float asp) { (void)asp; }
float recomp_present_aspect(float dflt) { return dflt; }
float recomp_wide_hud_k(void) { return 0.0f; }
void recomp_wide_set_gate(int (*gate)(void)) { (void)gate; }
void recomp_wide_client(unsigned cw, unsigned ch) { (void)cw; (void)ch; }
int nv2a_gpu_program_ok(void) { return 0; }
void nv2a_gpu_geo(Nv2aGpuGeo *g) { (void)g; }
void nv2a_gpu_census_cam(const float *c, const float *p, const char *g) { (void)c; (void)p; (void)g; }
void nv2a_gpu_census_stats(uint32_t *k, uint32_t *l, uint32_t *d) { *k = *l = *d = 0; }
int nv2a_gpu_program_capture(float *out) { (void)out; return 0; }
void nv2a_gpu_draw_program(const Nv2aGpuState *st, const Nv2aGpuProgram *pg,
                           uint32_t n, const uint32_t *idx, uint32_t ni)
{ (void)st; (void)pg; (void)n; (void)idx; (void)ni; }
void nv2a_gpu_draw_indexed(const Nv2aGpuState *st, const Nv2aGpuVertex *v,
                           uint32_t n, const uint32_t *idx, uint32_t ni)
{ (void)st; (void)v; (void)n; (void)idx; (void)ni; }

#endif
