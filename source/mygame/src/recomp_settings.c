/**
 * recomp_settings.c -- the in-game "Recomp Settings" screen.
 *
 * The game's Options menu (Game Settings, Audio/Video, Credits, Roll Call) is
 * EA Apt script inside mohfe.viv, which cannot be changed without shipping a
 * modified game file. So one of its entries is taken over at run time: when
 * the game asks for scrns\credits.big right after scrns\optionsMain.big (the
 * Credits item was picked in Options), a window of this program covers the
 * game and shows these settings; the game's own pad input is held at rest
 * meanwhile. Closing it presses B for the game so the Credits screen it
 * loaded behind backs out to Options.
 *
 * The choices live in recomp_settings.ini beside the exe. The ones that need
 * a restart (frame rate, resolution, fullscreen) become environment variables
 * at the next start (rs_startup, called first thing in WinMain); the mouse
 * speed and invert are read by input/mkb_input.c; the rest are live.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <math.h>

extern void (*g_xbox_open_hook)(const char *path);
extern volatile long g_input_block;
extern volatile unsigned long g_input_inject_b_until;
double mkb_get_sens(void);
void   mkb_set_sens(double v);
int    mkb_get_invert_y(void);
void   mkb_set_invert_y(int on);
int         mkb_gren_macro_get(void);
void        mkb_gren_macro_set(int on);
float  game_fov_get(void);
void   game_fov_set(float v);
float  game_ads_fov_get(void);
void   game_ads_fov_set(float v);
float  game_draw_get(void);
void   game_draw_set(float v);
int    game_cutscene_mode_get(void);
void   game_cutscene_mode_set(int m);
int    game_super_accuracy_get(void);
void   game_super_accuracy_set(int on);
int    game_blood_get(void);
void   game_blood_set(int l);
const char *game_blood_name(int l);
int    game_expsize_get(void);            /* recomp_manual.c: explosion size 0..4 (Normal, x1.5, x2, x3, x4) */
void   game_expsize_set(int l);
const char *game_expsize_name(int l);
int    game_asblast_get(void);            /* recomp_manual.c: air strike blast size 0..6 (x1 .. x12, default x8) */
void   game_asblast_set(int l);
const char *game_asblast_name(int l);
int    game_blood_color_get(void);
void   game_blood_color_set(int i);
const char *game_blood_color_name(int i);
int    game_blood_hue_get(void);
void   game_blood_hue_set(int h);
int    game_blood_sat_get(void);
void   game_blood_sat_set(int s);
int    game_blood_bright_get(void);
void   game_blood_bright_set(int v);
void   game_blood_custom_rgb(int rgb[3]);
int    texdec_texmod_get(void);
void   texdec_texmod_set(int on);
extern void recomp_osd_show(const char *msg);
volatile int snow_level = 3;
volatile int snow_map;
int    game_rain_cfg_get(int which);
void   game_rain_cfg_set(int which, int lv);
const char *game_rain_cfg_name(int which, int lv);
int    game_rain_cfg_pending(void);
int    game_blood_time_get(void);
void   game_blood_time_set(int i);
float  game_blood_time_seconds(void);
int    blood_puff_opt_get(int w);            /* blood_puff.c: 0 amount, 1 size, 2 pattern, 3 exit jet (indexes) */
int    blood_puff_opt_max(int w);
void   blood_puff_opt_set(int w, int v);
int    game_blood_style_get(void);
void   game_blood_style_set(int s);
int    game_keep_get(void);
void   game_keep_set(int n);
int    game_keep_max(void);
int    game_corpse60_get(void);           /* game_patches.c: Havok at a 60 Hz step (the flying corpses fix; may freeze the game) */
void   game_corpse60_set(int on);
extern volatile int g_show_fps;
int    recomp_screenfx_get(int kind);
int    game_stain_get(void);                 /* blood_stain.c: blood stains on walls and floor, 0 Off .. 3 High */
void   game_stain_set(int l);
unsigned game_stain_nodes(void);            /* blood_stain.c: decal node pool size (stain_nodes=, default 1500) */
void   game_stain_nodes_set(unsigned n);
int    game_stain_nodes_pending(void);
void   recomp_screenfx_set(int kind, int level);
int    lens_water_param_get(int i);
void   lens_water_param_set(int i, int v);
void   wpn_water_param_set(int i, int v);   /* weapon_water.c: the gun's copy takes the same controls */
int    recomp_screenfx_rain_style_get(void);
int    nv2a_gpu_weapon_lens_get(void);
void   nv2a_gpu_weapon_lens_set(int on);
void   recomp_screenfx_rain_style(int lens);
float  mkb_get_sprint_speed(void);
void   mkb_set_sprint_speed(float v);
float  mkb_get_sprint_time(void);
void   mkb_set_sprint_time(float v);
float  mkb_get_sprint_recover(void);
void   mkb_set_sprint_recover(float v);
float  nv2a_fog_mult_get(void);
void   nv2a_fog_mult_set(float v);
extern volatile int g_gpu_aniso;
extern volatile int g_gpu_parallax;            /* nv2a_gpu.c: 0 Off .. 3 High, parallax on walls, floors and ground */
extern volatile int g_gpu_xl;                  /* nv2a_gpu.c: explosion light 0 Off, 1 Low, 2 Normal, 3 High */
extern volatile int g_gpu_cs;                  /* nv2a_gpu.c: 0 Off .. 3 High, contact shadows (screen-space ray march toward the light) */
extern volatile int g_gpu_spec;                /* nv2a_gpu.c: 0 Off .. 3 High, sun shine on the ground and walls (screen-space specular from the depth normal) */
extern volatile int g_gpu_mb;                  /* nv2a_gpu.c: motion blur 0 Off, 1 Low, 2 Medium, 3 High (camera movement smeared over the world; weapon and HUD stay sharp) */
extern volatile int g_gpu_planes;             /* nv2a_gpu.c: sky planes 0 Off, 1 Few, 2 Normal, 3 Many (planes.c; pictures and sounds in mods\recomp\planes and mods\recomp\sounds\planes) */
extern volatile int g_planes_vol;             /* planes.c: the plane / explosion / anti-aircraft sounds' level in percent (0..150) */
extern volatile int g_gpu_sky;                /* nv2a_gpu.c: 0 Off, 1 Clouds, moon and stars, 2 the same with a heavier cloud cover (pictures in mods\recomp\sky) */
extern volatile int g_gpu_ao;                /* nv2a_gpu.c: 0 Off .. 3 High, screen-space ambient occlusion over the world */
extern volatile int g_gpu_filter;            /* nv2a_gpu.c: screen filter 0 Off, 1 35mm .. 7 chromatic aberration (screen_filter.c), over the world and gun, not the HUD */
extern volatile int g_sqm_on, g_sqm_shape, g_sqm_size, g_sqm_op, g_sqm_col;   /* squad_marker.c */
void sqm_preview(HDC dc, const RECT *r);
void texdec_sqm_changed(void);            /* nv2a_pb_exec.c: decode the marker's picture again */
extern volatile int g_gpu_filter_str;        /* nv2a_gpu.c: its strength 0 Low, 1 Medium, 2 High */
int sf_mode_count(void);                     /* toolkit screen_filter.c */
const char *sf_mode_name(int m);
int lprev_paint(HDC dc, const RECT *avail);   /* filter_preview.c: the rain-on-the-lens preview */
int fprev_paint(HDC dc, const RECT *avail, int mode, int str);   /* filter_preview.c: the live preview picture */
#define MKB_ACT_COUNT 18
#define MKB_PB_COUNT  16
int  mkb_action_count(void);
const char *mkb_action_label(int a);
int  mkb_action_keys(int a, unsigned short out[4]);
void mkb_action_set_keys(int a, const unsigned short *keys, int n);
unsigned short mkb_move_key(int dir);
void mkb_set_move_key(int dir, unsigned short code);
int  mkb_pad_buttons(int a, signed char pb[2]);
void mkb_action_set_pad(int a, const signed char pb[2]);
const char *mkb_pad_label(int pb);
void mkb_key_label(unsigned code, char *out, size_t n);
void mkb_bindings_reset(void);
void mkb_bindings_write(void *file);
void mkb_release_all(void);
int  game_stambar_get(void);
void game_stambar_set(int on);
int  game_stamstyle_get(void);
void game_stamstyle_set(int v);
int  game_scopewalk_get(void);
void game_scopewalk_set(int on);
int  game_slide_get(void);
void game_slide_set(int on);
extern volatile int g_mkb_aimreload_on, g_mkb_aimreload_set;   /* mkb_input.c */
int  game_health_regen_get(void);
void game_health_regen_set(int on);
int  game_aimassist_get(void);             /* ai_tuning.c: 1 = the game's own aim assist (bigger hit volumes on the easy levels), 0 = off */
void game_aimassist_set(int on);
int  game_heal_get(void);                  /* heal_anim.c (in game_patches.c): 0 Off, 1 On (morphine when the health is red, bandage when yellow / green) */
void game_heal_set(int m);
int  game_weight_get(void);                /* weight.c (in game_patches.c): 0 Off, 1 Light, 2 Normal, 3 Realistic: ammo, grenades and medkits carried slow the player */
void game_weight_set(int m);
int  game_pauseunf_get(void);             /* game_patches.c: 1 = the game waits while another program's window is in front */
void game_pauseunf_set(int v);
int  game_menuanim_get(void);             /* game_patches.c: 0 Original, 1 Fast, 2 Instant: the menus' screen-to-screen animations */
void game_menuanim_set(int m);
int  game_manreload_get(void);             /* game_patches.c: 0 Off (the game reloads an empty magazine by itself), 1 On (only the Reload button reloads) */
void game_manreload_set(int on);
int  nv2a_gpu_shader_preload_get(void);    /* nv2a_gpu.c: 0 Off, 1 Background (compiles the known shaders while the logos play), 2 Wait at start (a loading text, then the game starts) */
void nv2a_gpu_shader_preload_set(int mode);
int  game_armor_get(void);                 /* armor.c (in game_patches.c): 0 Off, 1 Few, 2 Normal, 3 Many shield drops */
void game_armor_set(int m);
int  game_smoke_get(void);                 /* smoke.c (in game_patches.c): 0 Off, 1 Few, 2 Normal, 3 Many canisters dropped by enemies */
void game_smoke_set(int m);
int  game_killcam_get(void);               /* kill_cam.c (in game_patches.c): 0 Off, 1 Long shots, 2 Every kill */
void game_killcam_set(int m);
int  game_killcamchance_get(void);         /* kill_cam.c: percent of the lethal shots that get the kill camera, 10..100 */
void game_killcamchance_set(int v);
int  game_deadeye_get(void);                /* dead_eye.c (in game_patches.c): 0 = the game's adrenaline, 1 = Dead Eye (time stops, red X marks, a volley at the end) */
void game_deadeye_set(int on);
int  game_meleeqte_get(void);               /* melee_counter.c (in game_patches.c): slow motion + a prompt when an enemy swings at you */
void game_meleeqte_set(int on);
int  game_ec_get(void);                   /* ai_tuning.c: Enemy count 1..5 (1 = off) */
void game_ec_set(int k);
int  hudhide_get(int i);                   /* hud_hide.c: one switch per HUD element (Show / Hide) */
void hudhide_set(int i, int v);
void hudhide_ini_write(FILE *f);
int  hudhide_ini_line(const char *line);
int  hudlay_count(void);                   /* hud_layout.c: Customize HUD, move / resize each HUD element */
void hued_paint(HDC mem, int W, int H, HFONT fnorm, HFONT fsmall);   /* hud_editor.c: the HUD editor page */
int  hued_mouse(HWND hw, int ev, int x, int y, int delta);
int  hued_key(WPARAM vk);
int  hued_band_bottom(void);
void hudlay_edit_set(int on);              /* 1 while the Customize HUD page is open: every element is drawn so it can be arranged */
const char *hudlay_label(int i);
void hudlay_get(int i, int *dx, int *dy, int *pct);
void hudlay_set(int i, int dx, int dy, int pct);
void hudlay_reset_all(void);
void hudlay_ini_write(FILE *f);
int  hudlay_ini_line(const char *line);
int  game_hitstyle_count(void);                  /* hit_style.c: the damage direction mark */
int  game_hitstyle_get(void);
void game_hitstyle_set(int i);
const char *game_hitstyle_name(int i);
int  game_hitstyle_pending(void);
int  game_hitstyle_opacity_get(void);
void game_hitstyle_opacity_set(int pct);
void game_hitstyle_ini_write(FILE *f);
void game_hitstyle_draw(HDC dc, const RECT *box, int sel);
int  game_hmstyle_count(void);                  /* hm_style.c: the hit marker picture (Original = the drawn X) */
int  game_hmstyle_get(void);
void game_hmstyle_set(int i);
const char *game_hmstyle_name(int i);
int  game_hmstyle_opacity_get(void);
void game_hmstyle_opacity_set(int pct);
void game_hmstyle_ini_write(FILE *f);
int  game_xhstyle_sys_get(void);                /* xh_style.c: 0 Original, 1 Game (the game's crosshair redrawn), 2 Free (our overlay) */
void game_xhstyle_sys_set(int i);
const char *game_xhstyle_sys_name(int i);
int  game_xhstyle_count(void);                  /* xh_style.c: the player's crosshair picture (Original = the game's own) */
int  game_xhstyle_get(void);
void game_xhstyle_set(int i);
const char *game_xhstyle_name(int i);
int  game_xhstyle_size_get(void);
void game_xhstyle_size_set(int pct);
int  game_xhstyle_opacity_get(void);
void game_xhstyle_opacity_set(int pct);
int  game_xhstyle_dot_get(void);
void game_xhstyle_dot_set(int on);
int  game_xhstyle_color_count(void);
int  game_xhstyle_color_get(int dot);
void game_xhstyle_color_set(int dot, int i);
const char *game_xhstyle_color_name(int i);
void game_xhstyle_ini_write(FILE *f);
void game_xhstyle_draw(HDC dc, const RECT *box, int sel);
void game_hmstyle_draw(HDC dc, const RECT *box, int sel);
int  game_cursorstyle_count(void);              /* cursor_style.c: the menu mouse pointer */
int  game_cursorstyle_get(void);
void game_cursorstyle_set(int i);
const char *game_cursorstyle_name(int i);
void game_cursorstyle_ini_write(FILE *f);
void game_cursorstyle_draw(HDC dc, const RECT *box, int sel);
void hudhide_rewrite(const WCHAR *rel, WCHAR *host, DWORD host_size);
int  game_friends_get(void);               /* ai_tuning.c: Squad mates 0 Normal, 1 Tough, 2 Weak */
void game_friends_set(int m);
int  game_dmgmode_get(void);               /* ai_tuning.c: Damage mode 0 Normal, 1 Low damage */
void game_dmgmode_set(int m);
int  game_hitmark_get(void);               /* ai_tuning.c: the X at the centre when the player's shot hits (white) or kills (red) */
void game_hitmark_set(int on);
int  game_ff_get(void);                    /* friendly_fire.c: the player's bullets hurt squad mates, theirs hurt the player */
void game_ff_set(int on);
int  game_unlock_get(void);                /* ai_tuning.c: Unlock all missions (mission select shows every mission as completed) */
void game_unlock_set(int on);
int  game_cheat_ammo_get(void);            /* game_patches.c: the game's own Unlimited Ammo cheat (byte 0x37279C) */
void game_cheat_ammo_set(int on);
int  game_cheat_god_get(void);             /* game_patches.c: the game's own Invincible cheat (byte 0x37279E) */
void game_cheat_god_set(int on);
void game_cheat_rally_request(void);       /* game_patches.c: the game's own Full adrenaline meter (Rally Bar Filled) cheat, same way */
void game_cheat_nemesis_request(void);     /* game_patches.c: the game's own Kill nemesis cheat, same way */
int  game_cheat_noshock_get(void);         /* game_patches.c: Disable shellshock (byte 0x51D6C4) */
void game_cheat_noshock_set(int on);
int  game_cheat_nohud_get(void);           /* game_patches.c: Disable HUD (byte 0x3785A5) */
void game_cheat_nohud_set(int on);
int  game_autoswitch_get(void);           /* game_patches.c: switch to the other weapon when the magazine runs dry */
void game_autoswitch_set(int on);
int  game_egren_get(void);               /* game_patches.c: enemy grenades 0 off, 1 low, 2 medium, 3 high */
void game_egren_set(int m);
int  game_egwarn_get(void);               /* game_patches.c: warning icon for every enemy grenade */
void game_egwarn_set(int on);
extern volatile int g_pickup_glint;
extern volatile int g_mosin_tone,g_mosin_shine,g_mosin_width,g_mosin_height,g_mosin_ao;
static int mosin_limit(int v,int lo,int hi) { return v<lo?lo:v>hi?hi:v; }
int  game_pain_get(void);                  /* game_sfx.c: pain / scream sounds of soldiers and the player (files in mods\recomp\sounds\pain) */
void game_pain_set(int on);
int  game_breath_get(void);                /* game_sfx.c: breathing while sprinting and when worn out (files in mods\recomp\sounds\breath) */
void game_breath_set(int on);
int  game_breathvol_get(void);             /* 10..100 */
void game_breathvol_set(int v);
int  game_painvol_get(void);               /* 10..100 */
int  game_holt_get(void);                  /* holt_voice.c: the player shouts his squad orders */
void game_holt_set(int on);
int  game_holtvol_get(void);               /* 10..100 */
void game_holtvol_set(int v);
int  game_airstrike_get(void);             /* airstrike.c */
void game_airstrike_set(int on);
int  game_airstrike_timer_get(void);
void game_airstrike_timer_set(int on);
void game_painvol_set(int v);
int  apu_echo_get(void);                    /* apu_dsp.c: room reverb 0 Off, 1 Low, 2 Medium, 3 High */
void apu_echo_set(int lv);
int  apu_surround_get(void);                /* apu_dsp.c: headphone surround 0 Off .. 3 High */
void apu_surround_set(int v);
int  game_whiz_get(void);                   /* game_sfx.c: bullet whiz (near miss) 0 Off, 1 Low, 2 Medium, 3 High */
void game_whiz_set(int lv);
int  apu_echo_cls_get(int c);               /* apu_dsp.c: echo level in percent per class: 0 dialogue, 1 music, 2 effects */
void apu_echo_cls_set(int c, int pct);
int  game_sway_get(void);                  /* game_sfx.c: the aim sways in a scope while the player's health is low */
void game_sway_set(int on);
int  game_swaystr_get(void);               /* 1..5 */
void game_swaystr_set(int v);
int  game_weaponlight_get(void);
void game_weaponlight_set(int v);
int  game_weapondirt_get(int kind);         /* recomp_manual.c: blood (0), dust (1), rain (2) on the first-person weapon, each 0 Off .. 3 High */
void game_weapondirt_set(int kind, int v);
int  game_gunsway_get(void);                /* recomp_manual.c: the weapon lags behind the camera turn (spring) */
void game_gunsway_set(int on);
int  game_cambob_get(void);                 /* recomp_manual.c: the view shakes with the steps, 0 Off 1 Low 2 Medium 3 High */
void game_cambob_set(int v);
int  game_fpbody_get(void);                 /* recomp_manual.c: the player's own body when looking down, 0 Off 1 On */
void game_fpbody_set(int v);
int  game_decap_get(void);                  /* ai_tuning.c: dismemberment, 0 Off 1 On */
void game_decap_set(int on);
int  game_gibs_get(void);                   /* gibs.c: a near blast takes the whole body apart, 0 Off 1 On */
void game_gibs_set(int on);
int  game_blood_flow_get(void);             /* blood_stain.c: running blood on walls (blood_flow.c) instead of the old wall splat */
void game_blood_flow_set(int v);
int  game_blood_flow_size_get(void);        /* blood_stain.c: how big the wall stains are (0..3) */
void game_blood_flow_size_set(int v);
int  game_blast_stain_get(void);            /* blood_stain.c: the big floor stain where a body is blown apart (0..3) */
void game_blast_stain_set(int v);
int  game_blood_pool_get(void);             /* blood_stain.c: blood pools under dead soldiers + marks of severed-limb jets (blood_pool.c) */
void game_blood_pool_set(int v);
int  game_autolean_get(void);                /* recomp_manual.c: the view leans round wall corners by itself, 0 Off 1 Low 2 Medium 3 High */
void game_autolean_set(int v);
int  game_recoil_get(void);                   /* high_recoil.c: per-bullet aim climb, 0 Original 1 Medium 2 High 3 Extreme */
void game_recoil_set(int v);
int  game_mount_get(void);                    /* high_recoil.c: aiming near a ledge steadies the gun, 0 Off 1 On */
void game_mount_set(int on);
int  game_gunswaystr_get(void);             /* 1..5 */
void game_gunswaystr_set(int v);
int  game_freecam_get(void);                /* recomp_manual.c: the free camera (Insert) */
void game_freecam_set(int on);
int  game_freecamworld_get(void);           /* 0 = the world stands still while it flies, 1 = it keeps running */
void game_freecamworld_set(int v);
int  game_freecamspeed_get(void);           /* 1..5 */
void game_freecamspeed_set(int v);
int  game_editor_get(void);                 /* map_editor.c (inside game_patches.c): the in-game map editor keys work */
void game_editor_set(int on);
int  texdec_crosshair_hide_get(void);     /* nv2a_pb_exec.c: hide the game's own aiming crosshair */
void texdec_crosshair_hide_set(int on);
int  game_eclvl_get(int lvl);              /* per difficulty on/off: 0 Recruit, 1 Veteran, 2 Elite, 3 Hero */
void game_eclvl_set(int lvl, int v);
int  game_grentm_get(void);
void game_grentm_set(int on);
int  game_rain_on_get(void);
void game_rain_on_set(int on);
int    game_cap_state(int toggle);
void   game_cap_set(int on);
int    game_culldbg_get(void);
void   game_culldbg_set(int v);
void   game_probe_arm(void);
int    game_lod_get(void);
void   game_lod_set(int idx);
int    game_fire_get(void);
void   game_fire_set(int idx);
const char *game_fire_name(int idx);
const char *game_lod_name(int idx);
extern volatile int g_gpu_fxaa;
volatile LONG g_auto_aim=1;
extern volatile int g_light_fx[5];
extern volatile int g_gpu_gamma, g_gpu_contrast, g_gpu_brightness, g_gpu_saturation;
int  mkb_get_icon_mode(void);
void mkb_set_icon_mode(int mode);
int  mkb_get_icon_style(void);
void mkb_set_icon_style(int style);

/* ---- the settings that need a restart ------------------------------------- */

#define RS_MAXLIST 12
static int  s_fps_list[RS_MAXLIST] = { 30, 60, 90, 120, 144, 240 };
static int  s_fps_n = 6;
static char s_res_list[RS_MAXLIST][16] = { "Default", "1280x720", "1280x800", "1920x1080", "2560x1440", "3840x2160" };
static int  s_res_n = 6;
static int  s_fps = 60, s_res = 0, s_full = 0;            /* chosen */
static int  s_split = 0, s_split_run = 0;                  /* split-screen pads: chosen / as this run started */static int  s_fps_run, s_res_run, s_full_run;             /* as this run started */
/* Aspect ratio: 0 = 4:3 (widescreen off), 1 = 16:9 (the game's own widescreen), 2 = 21:9, 3 = auto (the window's shape) */
static const char *const k_asp_names[] = { "4:3", "16:9", "21:9", "Auto", "16:10" };
static int rs_coop_fov[2]; /* 0 follows the game's lens */
static int s_campaign_coop, s_campaign_coop_run;
static struct { const char *key, *value; char *prior; } coop_launch[] = {
    { "RECOMP_COOP", "1" },
    { "RECOMP_COOP_SPLIT", "1" },
    { "RECOMP_COOP_BODY", "1" },
    { "RECOMP_HI_BODY", "1" },
    { "RECOMP_HI_TINT", "0.68,0.72,0.70" },
    { "RECOMP_HI_ARMLIGHT", "1" },
    { "RECOMP_HI_FX", "1" },
    { "RECOMP_MP_ANIM", "1" },
    { "RECOMP_MP_UPPER", "1" },
    { "RECOMP_MP_UPYAW", "0" },
    { "RECOMP_MP_MAXYAW", "80" },
    { "RECOMP_MP_FACE", "1" },
    { "RECOMP_MP_IDLEFACE", "1" },
    { "RECOMP_THIRD_HOLD", "1" },
    { "RECOMP_THIRD", "0" },
    { "RECOMP_SPLIT_PADS", "1" }
};
extern volatile int g_coop_names;
int game_coop_angle(int player) { return rs_coop_fov[player]; }
static int coop_angle_limit(int v) { return v < 60 ? 0 : v > 120 ? 120 : (v+2)/5*5; }
static int  s_asp = 1, s_asp_run = 1;
static char s_asp_env[24] = "";                            /* a custom RECOMP_ASPECT value (2.37 ...) kept as it was while the row is untouched */
static int  s_has_super = -1;                             /* the ini's Super Accuracy, -1 = not there */
static int  s_sdump, s_sdump_run;                         /* sound dump (RECOMP_SND_DUMP), chosen / as this run started */
static int  s_tdump, s_tdump_run;                        /* texture dump: 0 off, 1 PNG, 2 DDS; chosen / as this run started */
static int  s_enabled = 1;
#define RS_MAXLANG 8
static char s_lang_list[RS_MAXLANG][32] = { "english" };  /* "english" + every folder of languages\ */
static int  s_lang_n = 1;
static int  s_lang, s_lang_run;                           /* chosen / as this run started */
static int  s_rtl, s_curW, s_nomirror;
/* F1 window: where the player left it (moved by the red bar, resized by the edges), as 1/10000 of the game picture:
 * x, y, width, height. 0 = never touched: the middle of the game, 62% x 78%. ini menu_rect=x,y,w,h. */
static int  s_win_user, s_win_fx, s_win_fy, s_win_fw, s_win_fh;
static char s_mlang_list[RS_MAXLANG][32] = { "english" };   /* "english" + the packs that have a recomp_menu.txt */
static int  s_mlang_n = 1;
static int  s_mlang;
static int  s_slider_ui = 1;                  /* 1 = sliders beside multi-value rows, 0 = the old < value > rows only */
static void rs_load_menu(int idx);

static int rs_list_fps(int v)
{
    int i;
    for (i = 0; i < s_fps_n; i++)
        if (s_fps_list[i] == v)
            return i;
    if (s_fps_n < RS_MAXLIST) {
        s_fps_list[s_fps_n] = v;
        return s_fps_n++;
    }
    return 1;
}

static int rs_list_res(const char *v)
{
    int i;
    if (!v || !*v)
        return 0;
    for (i = 0; i < s_res_n; i++)
        if (!_stricmp(s_res_list[i], v))
            return i;
    if (s_res_n < RS_MAXLIST) {
        snprintf(s_res_list[s_res_n], sizeof s_res_list[0], "%s", v);
        return s_res_n++;
    }
    return 0;
}

/* Lines of the ini this screen does not write itself (the launcher's keys: widescreen, mkb, pin_game ...)
 * are kept when it is saved. They are collected before the rewrite and appended after the known keys. */
#define RS_KEEP_MAX 64
typedef struct { char line[200]; } RsLine;

static int rs_has_key(FILE *f, const char *key, size_t klen)
{
    char l[200];
    rewind(f);
    while (fgets(l, sizeof l, f))
        if (!strncmp(l, key, klen) && l[klen] == '=')
            return 1;
    fseek(f, 0, SEEK_END);
    return 0;
}

static void rs_save_known(FILE *f);

static void rs_save(void)
{
    RsLine *old = (RsLine *)calloc(RS_KEEP_MAX, sizeof(RsLine));
    int nold = 0, i;
    FILE *in, *tmp, *out;
    char buf[512];
    size_t got;

    in = fopen("recomp_settings.ini", "r");
    while (in && old && nold < RS_KEEP_MAX && fgets(old[nold].line, sizeof old[nold].line, in)) {
        old[nold].line[strcspn(old[nold].line, "\r\n")] = 0;
        if (old[nold].line[0] && old[nold].line[0] != ';' && strchr(old[nold].line, '='))
            nold++;
    }
    if (in)
        fclose(in);

    tmp = fopen("recomp_settings.ini.tmp", "w+");
    if (!tmp) {
        free(old);
        return;
    }
    rs_save_known(tmp);
    fseek(tmp, 0, SEEK_END);
    for (i = 0; i < nold; i++) {
        size_t klen = (size_t)(strchr(old[i].line, '=') - old[i].line);
        if (!rs_has_key(tmp, old[i].line, klen))
            fprintf(tmp, "%s\n", old[i].line);
    }
    free(old);

    out = fopen("recomp_settings.ini", "w");
    if (out) {
        rewind(tmp);
        while ((got = fread(buf, 1, sizeof buf, tmp)) > 0)
            fwrite(buf, 1, got, out);
        fclose(out);
    }
    fclose(tmp);
    remove("recomp_settings.ini.tmp");
}

static void rs_save_known(FILE *f)
{
    fprintf(f, "; Written by the in-game Recomp Settings screen (Options > Credits). Safe to edit by hand.\n");
    fprintf(f, "sens=%.2f\n", mkb_get_sens());
    fprintf(f, "invert_y=%d\n", mkb_get_invert_y());
    fprintf(f, "grenade_macro=%d\n", mkb_gren_macro_get());
    fprintf(f, "super_accuracy=%d\n", game_super_accuracy_get());
    fprintf(f, "blood=%d\n", game_blood_get());
    fprintf(f, "explosion_size=%d\n", game_expsize_get());
    fprintf(f, "airstrike_blast=%d\n", game_asblast_get());
    fprintf(f, "blood_color=%d\n", game_blood_color_get());
    fprintf(f, "blood_hue=%d\n", game_blood_hue_get());
    fprintf(f, "blood_sat=%d\n", game_blood_sat_get());
    fprintf(f, "blood_bright=%d\n", game_blood_bright_get());
    fprintf(f, "blood_time=%d\n", game_blood_time_get());
    fprintf(f, "blood_style=%d\n", game_blood_style_get());
    fprintf(f, "puff_amount=%d\n", blood_puff_opt_get(0));
    fprintf(f, "puff_size=%d\n", blood_puff_opt_get(1));
    fprintf(f, "puff_pattern=%d\n", blood_puff_opt_get(2));
    fprintf(f, "puff_jet=%d\n", blood_puff_opt_get(3));
    fprintf(f, "keep_corpses=0\n");                 /* old key: exes without the corpse ghost read it as "keep the game's own bodies alive" (broken), so it stays 0 */
    fprintf(f, "corpse_ghosts=%d\n", game_keep_get());
    fprintf(f, "corpse_60hz=%d\n", game_corpse60_get());
    fprintf(f, "fps_counter=%d\n", g_show_fps ? 1 : 0);
    fprintf(f, "screen_blood=%d\n", recomp_screenfx_get(0));
    fprintf(f, "screen_dirt=%d\n", recomp_screenfx_get(1));
    fprintf(f, "blood_stains=%d\n", game_stain_get());
    fprintf(f, "stain_nodes=%u\n", (unsigned)game_stain_nodes());
    fprintf(f, "lod=%d\n", game_lod_get());
    fprintf(f, "firecap=%d\n", game_fire_get());
    fprintf(f, "stamina_bar=%d\n", game_stambar_get());
    fprintf(f, "stamina_style=%d\n", game_stamstyle_get());
    fprintf(f, "scope_walk=%d\n", game_scopewalk_get());
    fprintf(f, "slide=%d\n", game_slide_get());
    fprintf(f, "aim_reload=%d\n", g_mkb_aimreload_on);
    fprintf(f, "health_regen=%d\n", game_health_regen_get());
    fprintf(f, "manual_reload=%d\n", game_manreload_get());
    fprintf(f, "armor=%d\n", game_armor_get());
    fprintf(f, "heal_anim=%d\n", game_heal_get());
    fprintf(f, "weight=%d\n", game_weight_get());
    fprintf(f, "menu_anim=%d\n", game_menuanim_get());
    fprintf(f, "pause_unfocus=%d\n", game_pauseunf_get());
    fprintf(f, "aim_assist=%d\n", game_aimassist_get());
    fprintf(f, "smoke=%d\n", game_smoke_get());
    fprintf(f, "kill_cam=%d\n", game_killcam_get());
    fprintf(f, "kill_cam_chance=%d\n", game_killcamchance_get());
    fprintf(f, "adrenaline_mode=%d\n", game_deadeye_get());
    fprintf(f, "melee_counter=%d\n", game_meleeqte_get());
    fprintf(f, "grenade_timer=%d\n", game_grentm_get());
    fprintf(f, "damage_mode=%d\n", game_dmgmode_get());
    fprintf(f, "hit_marker=%d\n", game_hitmark_get());
    fprintf(f, "friendly_fire=%d\n", game_ff_get());
    fprintf(f, "unlock_all=%d\n", game_unlock_get());
    fprintf(f, "cheat_ammo=%d\n", game_cheat_ammo_get());
    fprintf(f, "cheat_god=%d\n", game_cheat_god_get());
    fprintf(f, "cheat_noshock=%d\n", game_cheat_noshock_get());
    fprintf(f, "cheat_nohud=%d\n", game_cheat_nohud_get());
    fprintf(f, "auto_switch=%d\n", game_autoswitch_get());
    fprintf(f, "enemy_grenades=%d\n", game_egren_get());
    fprintf(f, "enemy_grenade_icon=%d\n", game_egwarn_get());
    fprintf(f, "pickup_glint=%d\n", g_pickup_glint);
    fprintf(f, "pain_sounds=%d\n", game_pain_get());
    fprintf(f, "pain_volume=%d\n", game_painvol_get());
    fprintf(f, "holt_voice=%d\n", game_holt_get());
    fprintf(f, "air_strike=%d\n", game_airstrike_get());
    fprintf(f, "air_strike_timer=%d\n", game_airstrike_timer_get());
    fprintf(f, "holt_volume=%d\n", game_holtvol_get());
    fprintf(f, "echo=%d\n", apu_echo_get());
    fprintf(f, "hp_surround=%d\n", apu_surround_get());
    fprintf(f, "bullet_whiz=%d\n", game_whiz_get());
    fprintf(f, "echo_dialogue=%d\n", apu_echo_cls_get(0));
    fprintf(f, "echo_music=%d\n", apu_echo_cls_get(1));
    fprintf(f, "echo_fx=%d\n", apu_echo_cls_get(2));
    fprintf(f, "breath_sounds=%d\n", game_breath_get());
    fprintf(f, "breath_volume=%d\n", game_breathvol_get());
    fprintf(f, "scope_sway=%d\n", game_sway_get());
    fprintf(f, "scope_sway_strength=%d\n", game_swaystr_get());
    fprintf(f, "weapon_lighting=%d\n", game_weaponlight_get());
    fprintf(f,"mosin_tone=%d\n",g_mosin_tone);
    fprintf(f,"mosin_shine=%d\n",g_mosin_shine);
    fprintf(f,"mosin_width=%d\n",g_mosin_width);
    fprintf(f,"mosin_height=%d\n",g_mosin_height);
    fprintf(f,"mosin_ao=%d\n",g_mosin_ao);
    fprintf(f, "weapon_blood=%d\n", game_weapondirt_get(0));
    fprintf(f, "weapon_dust=%d\n", game_weapondirt_get(1));
    fprintf(f, "weapon_rain=%d\n", game_weapondirt_get(2));
    fprintf(f, "weapon_lens=%d\n", nv2a_gpu_weapon_lens_get());    fprintf(f, "gun_sway=%d\n", game_gunsway_get());
    fprintf(f, "gun_sway_strength=%d\n", game_gunswaystr_get());
    fprintf(f, "camera_bob=%d\n", game_cambob_get());
    fprintf(f, "fp_body=%d\n", game_fpbody_get());
    fprintf(f, "third_person=%d\n", game_third_get());
    fprintf(f, "third_ads=%d\n", game_third_ads_get());
    fprintf(f, "third_dist=%d\n", game_third_cam_get(0));
    fprintf(f, "third_aimdist=%d\n", game_third_cam_get(1));
    fprintf(f, "third_side=%d\n", game_third_cam_get(2));
    fprintf(f, "third_up=%d\n", game_third_cam_get(3));
    fprintf(f, "third_fov=%d\n", game_third_cam_get(4));
    fprintf(f, "third_adsfov=%d\n", game_third_cam_get(5));
    fprintf(f, "fp_body_back=%d\n", hib_off_get(0));
    fprintf(f, "fp_body_side=%d\n", hib_off_get(1));
    fprintf(f, "fp_body_up=%d\n", hib_off_get(2));
    fprintf(f, "decap=%d\n", game_decap_get());
    fprintf(f, "gibs=%d\n", game_gibs_get());
    fprintf(f, "blood_flow=%d\n", game_blood_flow_get());
    fprintf(f, "blood_flow_size=%d\n", game_blood_flow_size_get());
    fprintf(f, "blast_stain=%d\n", game_blast_stain_get());
    fprintf(f, "blood_pool=%d\n", game_blood_pool_get());
    fprintf(f, "auto_lean=%d\n", game_autolean_get());
    fprintf(f, "weapon_recoil=%d\n", game_recoil_get());
    fprintf(f, "weapon_mount=%d\n", game_mount_get());
    fprintf(f, "freecam_world=%d\n", game_freecamworld_get());
    fprintf(f, "freecam_speed=%d\n", game_freecamspeed_get());
    fprintf(f, "map_editor=%d\n", game_editor_get());
    fprintf(f, "hide_crosshair=%d\n", texdec_crosshair_hide_get());
    fprintf(f, "enemy_count=%d\n", game_ec_get());
    fprintf(f, "friends_mode=%d\n", game_friends_get());
    hudhide_ini_write(f);
    hudlay_ini_write(f);
    game_hitstyle_ini_write(f);
    game_hmstyle_ini_write(f);
    game_xhstyle_ini_write(f);
    game_cursorstyle_ini_write(f);
    fprintf(f, "snow=%d\n", snow_level);
    fprintf(f, "rain=%d\n", game_rain_on_get());
    fprintf(f, "screen_rain=%d\n", recomp_screenfx_get(2));
    fprintf(f, "rain_lens=%d\n", recomp_screenfx_rain_style_get());
    for (int i = 0; i < 12; ++i)
        fprintf(f, "%s%d", i ? "," : "rain_lens_p=", lens_water_param_get(i));
    fputc('\n', f);
    fprintf(f, "rain_amount=%d\n", game_rain_cfg_get(0));
    fprintf(f, "rain_size=%d\n", game_rain_cfg_get(1));
    fprintf(f, "rain_speed=%d\n", game_rain_cfg_get(2));
    fprintf(f, "texdump=%d\n", s_tdump);
    fprintf(f, "texmod=%d\n", texdec_texmod_get());
    fprintf(f, "sounddump=%d\n", s_sdump);
    fprintf(f, "cutscenes=%s\n", game_cutscene_mode_get() == 2 ? "off" : game_cutscene_mode_get() == 1 ? "play" : "skip");
    fprintf(f, "fps=%d\n", s_fps_list[s_fps]);
    fprintf(f, "res=%s\n", s_res ? s_res_list[s_res] : "");
    fprintf(f, "fullscreen=%d\n", s_full);
    fprintf(f, "widescreen=%d\n", s_asp != 0);
    fprintf(f, "aspect=%s\n", s_asp == s_asp_run && s_asp_env[0] ? s_asp_env : k_asp_names[s_asp]);
    fprintf(f, "split_pads=%d\ncoop_campaign=%d\n", s_split, s_campaign_coop);
    fprintf(f, "coop_fov1=%d\ncoop_fov2=%d\ncoop_names=%d\n", rs_coop_fov[0], rs_coop_fov[1], g_coop_names);
    fprintf(f, "sprint_speed=%.2f\n", mkb_get_sprint_speed());
    fprintf(f, "sprint_time=%.1f\n", mkb_get_sprint_time());
    fprintf(f, "sprint_recover=%.1f\n", mkb_get_sprint_recover());
    fprintf(f, "fog=%.1f\n", nv2a_fog_mult_get());
    fprintf(f, "aniso=%d\n", g_gpu_aniso);
    fprintf(f, "fxaa=%d\n", g_gpu_fxaa);
    fprintf(f, "auto_aim=%ld\n", g_auto_aim);
    fprintf(f, "lens_flare=%d\n", g_light_fx[0]);
    fprintf(f, "starburst=%d\n", g_light_fx[2]);
    fprintf(f, "lens_dirt=%d\n", g_light_fx[3]);
    fprintf(f, "light_dazzle=%d\n", g_light_fx[4]);
    fprintf(f, "grade_gamma=%d\n", g_gpu_gamma);
    fprintf(f, "grade_contrast=%d\n", g_gpu_contrast);
    fprintf(f, "grade_brightness=%d\n", g_gpu_brightness);
    fprintf(f, "grade_saturation=%d\n", g_gpu_saturation);
    fprintf(f, "parallax=%d\n", g_gpu_parallax);
    fprintf(f, "ao=%d\n", g_gpu_ao);
    fprintf(f, "contact_shadows=%d\n", g_gpu_cs);
    fprintf(f, "explosion_light=%d\n", g_gpu_xl);
    fprintf(f, "surface_shine=%d\n", g_gpu_spec);
    fprintf(f, "sky=%d\n", g_gpu_sky);
    fprintf(f, "sky_planes=%d\n", g_gpu_planes);
    fprintf(f, "sky_planes_volume=%d\n", g_planes_vol);
    fprintf(f, "shader_preload=%d\n", nv2a_gpu_shader_preload_get());
    fprintf(f, "motion_blur=%d\n", g_gpu_mb);
    fprintf(f, "screen_filter=%d\n", g_gpu_filter);
    fprintf(f, "screen_filter_strength=%d\n", g_gpu_filter_str);
    fprintf(f, "squad_marker=%d,%d,%d,%d,%d\n", g_sqm_on, g_sqm_shape, g_sqm_size, g_sqm_op, g_sqm_col);
    fprintf(f, "language=%s\n", s_lang_list[s_lang]);
    fprintf(f, "menu_lang=%s\n", s_mlang_list[s_mlang]);
    fprintf(f, "slider_ui=%d\n", s_slider_ui);
    if (s_win_user)
        fprintf(f, "menu_rect=%d,%d,%d,%d\n", s_win_fx, s_win_fy, s_win_fw, s_win_fh);
    fprintf(f, "icons=%s\n", mkb_get_icon_mode() == 1 ? "pad" : mkb_get_icon_mode() == 2 ? "keyboard" : "auto");
    {
        static const char *const k_icon_style_ini[5] = { "xbox", "xbox360", "ps2", "ps4", "ps5" };
        fprintf(f, "icon_style=%s\n", k_icon_style_ini[mkb_get_icon_style() % 5]);
    }
    mkb_bindings_write(f);
}

static void rs_putenv(const char *name, const char *val)
{
    char buf[64];
    snprintf(buf, sizeof buf, "%s=%s", name, val ? val : "");
    _putenv(buf);
}

static const WCHAR *const rs_weapon_levels[] = {
    L"1_1", L"1_2", L"1_4", L"1_5", L"1_8", L"1_9",
    L"1_11", L"1_15", L"1_21", L"1_22", L"1_24"
};
int g_campaign_weapons;

static int rs_weapon_file(const WCHAR *path)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    return GetFileAttributesExW(path, GetFileExInfoStandard, &info) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && info.nFileSizeLow != 0;
}

/* The launcher makes a mission's three files on request (Advanced tab): a mission without them stays the original one. */
int rs_level_weapons_ready(const char *level)
{
    static const WCHAR *const suffix[] = {L"level_a.str.allweapons", L"scr.abk", L"audio.ubr"};
    WCHAR path[MAX_PATH];
    for (size_t j = 0; j < _countof(suffix); ++j) {
        swprintf_s(path, MAX_PATH, L"mods\\recomp\\levelpatch\\%hs_%ls", level, suffix[j]);
        if (!rs_weapon_file(path)) return 0;
    }
    return 1;
}

/* The larger arena must be selected before the first mission loads. */
static void rs_campaign_weapons_init(void)
{
    char names[80] = "";
    int n = 0;
    if (getenv("RECOMP_LEVELPATCH") || getenv("RECOMP_MP_BAZOOKA_TEST") ||
        getenv("RECOMP_ALL_WEAPONS_1_2")) return;
    if (!rs_weapon_file(L"mods\\maps\\props_allweapons.txt") ||
        !rs_weapon_file(L"mods\\recomp\\levelpatch\\m9_ground.bin") ||
        !rs_weapon_file(L"mods\\recomp\\levelpatch\\weapon_ground.bin")) return;
    for (size_t i = 0; i < _countof(rs_weapon_levels); ++i) {
        char level[8];
        snprintf(level, sizeof level, "%ls", rs_weapon_levels[i]);
        if (!rs_level_weapons_ready(level)) continue;
        n++;
        strcat_s(names, sizeof names, " ");
        strcat_s(names, sizeof names, level);
    }
    if (!n) {
        fprintf(stderr, "[WEAPONS] No mission prepared, using original campaign files\n");
        return;
    }
    rs_putenv("RECOMP_ALL_WEAPONS_1_2", "1");
    rs_putenv("RECOMP_MP_BAZOOKA_TEST", "1");
    rs_putenv("RECOMP_LEVELPATCH", "1");
    g_campaign_weapons = 1;
    fprintf(stderr, "[WEAPONS] %d of %d campaign missions enabled:%s\n", n, (int)_countof(rs_weapon_levels), names);
}

/* Called first thing in WinMain, before anything reads the environment. */
void rs_startup(void)
{
    char line[160];
    FILE *f;
    int ini_fps = 0, ini_full = -1;
    int ini_cut = -1;                 /* cutscenes: 0 play + button skips, 1 play, 2 never show */
    int ini_sdump = 0, has_sdump = 0; /* sound dump: same rule as the texture dump */
    int ini_tdump = 0, has_tdump = 0; /* texture dump: the ini's choice (when it has one) beats RECOMP_TEX_DUMP */
    char ini_res[24] = "";
    int has_res = 0;
    char ini_lang[32] = "", ini_mlang[32] = "";
    const char *e;
    WIN32_FIND_DATAA fd;
    HANDLE hf;

    /* Started from Explorer or the launcher, stderr goes nowhere: keep the last log and write this run's to
     * play_log.txt (a .bat that already redirects stderr keeps doing so). */
    if (GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_UNKNOWN || getenv("RECOMP_RESTARTED")) {
        MoveFileExA("play_log.txt", "play_log_prev.txt", MOVEFILE_REPLACE_EXISTING);
        freopen("play_log.txt", "w", stderr);
    }

    rs_campaign_weapons_init();
    hf = FindFirstFileA("languages\\*", &fd);          /* language packs: languages\<name>\DATA\... */
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.' && s_lang_n < RS_MAXLANG
                && strlen(fd.cFileName) < sizeof s_lang_list[0] && _stricmp(fd.cFileName, "english"))
                snprintf(s_lang_list[s_lang_n++], sizeof s_lang_list[0], "%s", fd.cFileName);
        } while (FindNextFileA(hf, &fd));
        FindClose(hf);
    }
    {
        const char *off = getenv("RECOMP_SETTINGS_MENU");
        if (off && *off == '0')
            s_enabled = 0;
    }
    f = fopen("recomp_settings.ini", "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "slider_ui=", 10)) {
            s_slider_ui = atoi(line + 10) != 0;
        } else if (!strncmp(line, "menu_lang=", 10)) {
            snprintf(ini_mlang, sizeof ini_mlang, "%s", line + 10);
        } else if (!strncmp(line, "language=", 9)) {
            snprintf(ini_lang, sizeof ini_lang, "%s", line + 9);
        } else if (!strncmp(line, "super_accuracy=", 15)) {
            s_has_super = atoi(line + 15) != 0;
        } else if (!strncmp(line, "blood=", 6)) {
            rs_putenv("RECOMP_BLOOD", line + 6);
        } else if (!strncmp(line, "explosion_size=", 15)) {
            rs_putenv("RECOMP_EXPLOSION_SIZE", line + 15);
        } else if (!strncmp(line, "airstrike_blast=", 16)) {
            rs_putenv("RECOMP_AS_BLAST", line + 16);
        } else if (!strncmp(line, "blood_color=", 12)) {
            rs_putenv("RECOMP_BLOOD_COLOR", line + 12);
        } else if (!strncmp(line, "blood_hue=", 10)) {
            rs_putenv("RECOMP_BLOOD_HUE", line + 10);
        } else if (!strncmp(line, "blood_sat=", 10)) {
            rs_putenv("RECOMP_BLOOD_SAT", line + 10);
        } else if (!strncmp(line, "blood_bright=", 13)) {
            rs_putenv("RECOMP_BLOOD_BRIGHT", line + 13);
        } else if (!strncmp(line, "blood_style=", 12)) {
            rs_putenv("RECOMP_BLOOD_STYLE", line + 12);
        } else if (!strncmp(line, "puff_amount=", 12)) {
            rs_putenv("RECOMP_PUFF_AMOUNT", line + 12);
        } else if (!strncmp(line, "puff_size=", 10)) {
            rs_putenv("RECOMP_PUFF_SIZE_OPT", line + 10);
        } else if (!strncmp(line, "puff_pattern=", 13)) {
            rs_putenv("RECOMP_PUFF_PATTERN", line + 13);
        } else if (!strncmp(line, "puff_jet=", 9)) {
            rs_putenv("RECOMP_PUFF_JET", line + 9);
        } else if (!strncmp(line, "blood_time=", 11)) {
            rs_putenv("RECOMP_BLOOD_TIME", line + 11);
        } else if (!strncmp(line, "corpse_ghosts=", 14)) {
            rs_putenv("RECOMP_CORPSE_GHOSTS", line + 14);   /* read by cg_poll (game_patches.c); the old keep_corpses key is ignored here */
        } else if (!strncmp(line, "corpse_60hz=", 12)) {
            rs_putenv("RECOMP_CORPSE_60HZ", line + 12);
        } else if (!strncmp(line, "fps_counter=", 12)) {
            rs_putenv("RECOMP_FPS_COUNTER", line + 12);
        } else if (!strncmp(line, "screen_blood=", 13)) {
            rs_putenv("RECOMP_SCREEN_BLOOD", line + 13);
        } else if (!strncmp(line, "screen_dirt=", 12)) {
            rs_putenv("RECOMP_SCREEN_DIRT", line + 12);
        } else if (!strncmp(line, "blood_stains=", 13)) {
            rs_putenv("RECOMP_BLOOD_STAINS", line + 13);
        } else if (!strncmp(line, "stain_nodes=", 12)) {
            rs_putenv("RECOMP_STAIN_NODES", line + 12);
        } else if (!strncmp(line, "firecap=", 8)) {
            rs_putenv("RECOMP_FIRE_CAP", line + 8);
        } else if (!strncmp(line, "lod=", 4)) {
            rs_putenv("RECOMP_LOD", line + 4);
        } else if (!strncmp(line, "stamina_bar=", 12)) {
            rs_putenv("RECOMP_STAMINA_BAR", line + 12);
        } else if (!strncmp(line, "stamina_style=", 14)) {
            rs_putenv("RECOMP_STAMINA_STYLE", line + 14);
        } else if (!strncmp(line, "aim_reload=", 11)) {
            rs_putenv("RECOMP_AIM_RELOAD", line + 11);
        } else if (!strncmp(line, "slide=", 6)) {
            rs_putenv("RECOMP_SLIDE", line + 6);
        } else if (!strncmp(line, "scope_walk=", 11)) {
            rs_putenv("RECOMP_SCOPE_WALK", line + 11);
        } else if (!strncmp(line, "health_regen=", 13)) {
            rs_putenv("RECOMP_HEALTH_REGEN", line + 13);
        } else if (!strncmp(line, "manual_reload=", 14)) {
            rs_putenv("RECOMP_MANUAL_RELOAD", line + 14);
        } else if (!strncmp(line, "shader_preload=", 15)) {
            rs_putenv("RECOMP_SHADER_PRELOAD", line + 15);
        } else if (!strncmp(line, "armor=", 6)) {
            rs_putenv("RECOMP_ARMOR", line + 6);
        } else if (!strncmp(line, "weight=", 7)) {
            rs_putenv("RECOMP_WEIGHT", line + 7);
        } else if (!strncmp(line, "menu_anim=", 10)) {
            rs_putenv("RECOMP_MENU_ANIM", line + 10);
        } else if (!strncmp(line, "pause_unfocus=", 14)) {
            rs_putenv("RECOMP_PAUSE_UNFOCUS", line + 14);
        } else if (!strncmp(line, "heal_anim=", 10)) {
            rs_putenv("RECOMP_HEAL_ANIM", line + 10);
        } else if (!strncmp(line, "aim_assist=", 11)) {
            rs_putenv("RECOMP_AIM_ASSIST", line + 11);
        } else if (!strncmp(line, "smoke=", 6)) {
            rs_putenv("RECOMP_SMOKE", line + 6);
        } else if (!strncmp(line, "kill_cam=", 9)) {
            rs_putenv("RECOMP_KILLCAM", line + 9);
        } else if (!strncmp(line, "kill_cam_chance=", 16)) {
            rs_putenv("RECOMP_KILLCAM_CHANCE", line + 16);
        } else if (!strncmp(line, "adrenaline_mode=", 16)) {
            rs_putenv("RECOMP_ADRENALINE_MODE", line + 16);
        } else if (!strncmp(line, "melee_counter=", 14)) {
            rs_putenv("RECOMP_MELEE_QTE", line + 14);
        } else if (!strncmp(line, "enemy_count=", 12)) {
            rs_putenv("RECOMP_ENEMY_COUNT", line + 12);
        } else if (!strncmp(line, "menu_rect=", 10)) {
            int x, y, w, h;
            if (sscanf(line + 10, "%d,%d,%d,%d", &x, &y, &w, &h) == 4 && w >= 1500 && w <= 10000 && h >= 1500 && h <= 10000
                && x >= 0 && y >= 0 && x + w <= 10050 && y + h <= 10050) {
                s_win_fx = x; s_win_fy = y; s_win_fw = w; s_win_fh = h;
                s_win_user = 1;
            }
        } else if (!strncmp(line, "enemy_count_", 12)) {
            /* the per-difficulty switches were removed (Enemy count applies on every difficulty); old lines are ignored */
        } else if (!strncmp(line, "hit_opacity=", 12)) {
            rs_putenv("RECOMP_HIT_OPACITY", line + 12);
        } else if (!strncmp(line, "hit_style=", 10)) {
            rs_putenv("RECOMP_HIT_STYLE", line + 10);
        } else if (!strncmp(line, "hit_marker_style=", 17)) {
            rs_putenv("RECOMP_HM_STYLE", line + 17);
        } else if (!strncmp(line, "hit_marker_opacity=", 19)) {
            rs_putenv("RECOMP_HM_OPACITY", line + 19);
        } else if (!strncmp(line, "crosshair_system=", 17)) {
            rs_putenv("RECOMP_XH_SYSTEM", line + 17);
        } else if (!strncmp(line, "crosshair_game_style=", 21)) {
            rs_putenv("RECOMP_XH_GAME_STYLE", line + 21);
        } else if (!strncmp(line, "crosshair_style=", 16)) {
            rs_putenv("RECOMP_XH_STYLE", line + 16);
        } else if (!strncmp(line, "crosshair_size=", 15)) {
            rs_putenv("RECOMP_XH_SIZE", line + 15);
        } else if (!strncmp(line, "crosshair_opacity=", 18)) {
            rs_putenv("RECOMP_XH_OPACITY", line + 18);
        } else if (!strncmp(line, "crosshair_dot=", 14)) {
            rs_putenv("RECOMP_XH_DOT", line + 14);
        } else if (!strncmp(line, "crosshair_color=", 16)) {
            rs_putenv("RECOMP_XH_COLOR", line + 16);
        } else if (!strncmp(line, "crosshair_dot_color=", 20)) {
            rs_putenv("RECOMP_XH_DOT_COLOR", line + 20);
        } else if (!strncmp(line, "mouse_cursor=", 13)) {
            rs_putenv("RECOMP_CURSOR_STYLE", line + 13);
        } else if (hudhide_ini_line(line)) {
            /* hud_hide_<id>= (hud_hide.c) */
        } else if (hudlay_ini_line(line)) {
            /* hud_pos_<id>= (hud_layout.c) */
        } else if (!strncmp(line, "friends_mode=", 13)) {
            rs_putenv("RECOMP_FRIENDS", line + 13);
        } else if (!strncmp(line, "damage_mode=", 12)) {
            rs_putenv("RECOMP_DAMAGE_MODE", line + 12);
        } else if (!strncmp(line, "hud_proportions=", 16)) {
            /* the option was removed again; an old line is ignored */
        } else if (!strncmp(line, "hit_marker=", 11)) {
            rs_putenv("RECOMP_HIT_MARKER", line + 11);
        } else if (!strncmp(line, "friendly_fire=", 14)) {
            rs_putenv("RECOMP_FRIENDLY_FIRE", line + 14);
        } else if (!strncmp(line, "unlock_all=", 11)) {
            rs_putenv("RECOMP_UNLOCK_ALL", line + 11);
        } else if (!strncmp(line, "cheat_ammo=", 11)) {
            rs_putenv("RECOMP_CHEAT_AMMO", line + 11);
        } else if (!strncmp(line, "cheat_god=", 10)) {
            rs_putenv("RECOMP_CHEAT_GOD", line + 10);
        } else if (!strncmp(line, "cheat_noshock=", 14)) {
            rs_putenv("RECOMP_CHEAT_NOSHOCK", line + 14);
        } else if (!strncmp(line, "cheat_nohud=", 12)) {
            rs_putenv("RECOMP_CHEAT_NOHUD", line + 12);
        } else if (!strncmp(line, "wheel_up=", 9) || !strncmp(line, "wheel_down=", 11)) {
            /* the wheel options were removed again (the wheel is Change weapon); an old line is ignored */
        } else if (!strncmp(line, "grenade_macro=", 14)) {
            rs_putenv("RECOMP_GRENADE_MACRO", line + 14);
        } else if (!strncmp(line, "auto_switch=", 12)) {
            rs_putenv("RECOMP_AUTO_SWITCH", line + 12);
        } else if (!strncmp(line, "enemy_grenades=", 15)) {
            rs_putenv("RECOMP_ENEMY_GRENADES", line + 15);
        } else if (!strncmp(line, "pickup_glint=", 13)) {
            g_pickup_glint = atoi(line + 13) != 0;
        } else if (!strncmp(line, "enemy_grenade_icon=", 19)) {
            rs_putenv("RECOMP_ENEMY_GRENADE_ICON", line + 19);
        } else if (!strncmp(line, "pain_sounds=", 12)) {
            rs_putenv("RECOMP_PAIN_SOUNDS", line + 12);
        } else if (!strncmp(line, "hp_surround=", 12)) {
            rs_putenv("RECOMP_SURROUND", line + 12);
        } else if (!strncmp(line, "echo=", 5)) {
            rs_putenv("RECOMP_ECHO", line + 5);
        } else if (!strncmp(line, "bullet_whiz=", 12)) {
            rs_putenv("RECOMP_WHIZ", line + 12);
        } else if (!strncmp(line, "echo_dialogue=", 14)) {
            rs_putenv("RECOMP_ECHO_DIALOGUE", line + 14);
        } else if (!strncmp(line, "echo_music=", 11)) {
            rs_putenv("RECOMP_ECHO_MUSIC", line + 11);
        } else if (!strncmp(line, "echo_fx=", 8)) {
            rs_putenv("RECOMP_ECHO_FX", line + 8);
        } else if (!strncmp(line, "air_strike=", 11)) {
            rs_putenv("RECOMP_AIRSTRIKE", line + 11);
        } else if (!strncmp(line, "air_strike_timer=", 17)) {
            rs_putenv("RECOMP_AIRSTRIKE_TIMER", line + 17);
        } else if (!strncmp(line, "holt_voice=", 11)) {
            rs_putenv("RECOMP_HOLT", line + 11);
        } else if (!strncmp(line, "holt_volume=", 12)) {
            rs_putenv("RECOMP_HOLT_VOLUME", line + 12);
        } else if (!strncmp(line, "pain_volume=", 12)) {
            rs_putenv("RECOMP_PAIN_VOLUME", line + 12);
        } else if (!strncmp(line, "breath_sounds=", 14)) {
            rs_putenv("RECOMP_BREATH", line + 14);
        } else if (!strncmp(line, "breath_volume=", 14)) {
            rs_putenv("RECOMP_BREATH_VOLUME", line + 14);
        } else if (!strncmp(line, "scope_sway=", 11)) {
            rs_putenv("RECOMP_SCOPE_SWAY", line + 11);
        } else if (!strncmp(line, "scope_sway_strength=", 20)) {
            rs_putenv("RECOMP_SCOPE_SWAY_STRENGTH", line + 20);
        } else if (!strncmp(line,"mosin_tone=",11)) {
            g_mosin_tone=mosin_limit(atoi(line+11),10,100);
        } else if (!strncmp(line,"mosin_shine=",12)) {
            g_mosin_shine=mosin_limit(atoi(line+12),0,200);
        } else if (!strncmp(line,"mosin_width=",12)) {
            g_mosin_width=mosin_limit(atoi(line+12),0,100);
        } else if (!strncmp(line,"mosin_height=",13)) {
            g_mosin_height=mosin_limit(atoi(line+13),0,200);
        } else if (!strncmp(line,"mosin_ao=",9)) {
            g_mosin_ao=mosin_limit(atoi(line+9),0,150);
        } else if (!strncmp(line, "weapon_lighting=", 16)) {
            game_weaponlight_set(atoi(line + 16));
        } else if (!strncmp(line, "weapon_blood=", 13)) {
            rs_putenv("RECOMP_WEAPON_BLOOD", line + 13);
        } else if (!strncmp(line, "weapon_dust=", 12)) {
            rs_putenv("RECOMP_WEAPON_DUST", line + 12);
        } else if (!strncmp(line, "weapon_lens=", 12)) {
            rs_putenv("RECOMP_WEAPON_LENS", line + 12);
        } else if (!strncmp(line, "weapon_rain=", 12)) {
            rs_putenv("RECOMP_WEAPON_RAIN", line + 12);        } else if (!strncmp(line, "gun_sway=", 9)) {
            rs_putenv("RECOMP_GUN_SWAY", line + 9);
        } else if (!strncmp(line, "gun_sway_strength=", 18)) {
            rs_putenv("RECOMP_GUN_SWAY_STRENGTH", line + 18);
        } else if (!strncmp(line, "camera_bob=", 11)) {
            rs_putenv("RECOMP_CAM_BOB", line + 11);
        } else if (!strncmp(line, "fp_body_back=", 13) || !strncmp(line, "fp_body_side=", 13) || !strncmp(line, "fp_body_up=", 11)) {
            char v[32];
            const char *val = strchr(line, '=') + 1;
            snprintf(v, sizeof v, "%.2f", atoi(val) * 0.01);
            rs_putenv(line[8] == 'b' ? "RECOMP_HI_BACK" : line[8] == 's' ? "RECOMP_HI_SIDE" : "RECOMP_HI_UP", v);
        } else if (!strncmp(line, "third_dist=", 11)) {
            char v[32];
            snprintf(v, sizeof v, "%.2f", atoi(line + 11) * 0.01);
            rs_putenv("RECOMP_THIRD_DIST", v);
        } else if (!strncmp(line, "third_aimdist=", 14)) {
            char v[32];
            snprintf(v, sizeof v, "%.2f", atoi(line + 14) * 0.01);
            rs_putenv("RECOMP_THIRD_AIMDIST", v);
        } else if (!strncmp(line, "third_side=", 11)) {
            char v[32];
            snprintf(v, sizeof v, "%.2f", atoi(line + 11) * 0.01);
            rs_putenv("RECOMP_THIRD_SIDE", v);
        } else if (!strncmp(line, "third_up=", 9)) {
            char v[32];
            snprintf(v, sizeof v, "%.2f", atoi(line + 9) * 0.01);
            rs_putenv("RECOMP_THIRD_UP", v);
        } else if (!strncmp(line, "third_fov=", 10)) {
            rs_putenv("RECOMP_THIRD_FOV", line + 10);
        } else if (!strncmp(line, "third_adsfov=", 13)) {
            rs_putenv("RECOMP_THIRD_ADSFOV", line + 13);
        } else if (!strncmp(line, "third_ads=", 10)) {
            rs_putenv("RECOMP_THIRD_ADS", line + 10);
        } else if (!strncmp(line, "third_person=", 13)) {
            rs_putenv("RECOMP_THIRD", line + 13);
        } else if (!strncmp(line, "fp_body=", 8)) {
            rs_putenv("RECOMP_FP_BODY", line + 8);
        } else if (!strncmp(line, "decap=", 6)) {
            rs_putenv("RECOMP_DECAP", line + 6);
        } else if (!strncmp(line, "gibs=", 5)) {
            rs_putenv("RECOMP_GIBS", line + 5);
        } else if (!strncmp(line, "blood_flow=", 11)) {
            rs_putenv("RECOMP_BLOOD_FLOW", line + 11);
        } else if (!strncmp(line, "blood_flow_size=", 16)) {
            rs_putenv("RECOMP_BLOOD_FLOW_SIZE", line + 16);
        } else if (!strncmp(line, "blast_stain=", 12)) {
            rs_putenv("RECOMP_BLAST_STAIN", line + 12);
        } else if (!strncmp(line, "blood_pool=", 11)) {
            rs_putenv("RECOMP_BLOOD_POOL", line + 11);
        } else if (!strncmp(line, "auto_lean=", 10)) {
            rs_putenv("RECOMP_AUTO_LEAN", line + 10);
        } else if (!strncmp(line, "weapon_recoil=", 14)) {
            rs_putenv("RECOMP_RECOIL", line + 14);
        } else if (!strncmp(line, "weapon_mount=", 13)) {
            rs_putenv("RECOMP_MOUNT", line + 13);
        } else if (!strncmp(line, "freecam_world=", 14)) {
            rs_putenv("RECOMP_FREECAM_WORLD", line + 14);
        } else if (!strncmp(line, "freecam_speed=", 14)) {
            rs_putenv("RECOMP_FREECAM_SPEED", line + 14);
        } else if (!strncmp(line, "map_editor=", 11)) {
            rs_putenv("RECOMP_EDITOR", line + 11);
        } else if (!strncmp(line, "hide_crosshair=", 15)) {
            rs_putenv("RECOMP_HIDE_CROSSHAIR", line + 15);
        } else if (!strncmp(line, "grenade_timer=", 14)) {
            rs_putenv("RECOMP_GRENADE_TIMER", line + 14);
        } else if (!strncmp(line, "snow=", 5)) {
            int v = atoi(line + 5);
            snow_level = v >= 0 && v <= 8 ? v : 3;
        } else if (!strncmp(line, "rain=", 5)) {
            rs_putenv("RECOMP_RAIN", line + 5);
        } else if (!strncmp(line, "screen_rain=", 12)) {
            rs_putenv("RECOMP_SCREEN_RAIN", line + 12);
        } else if (!strncmp(line, "rain_lens_p=", 12)) {
            rs_putenv("RECOMP_LENS_P", line + 12);
        } else if (!strncmp(line, "rain_lens=", 10)) {
            rs_putenv("RECOMP_RAIN_LENS", line + 10);
        } else if (!strncmp(line, "rain_amount=", 12)) {
            rs_putenv("RECOMP_RAIN_AMOUNT", line + 12);
        } else if (!strncmp(line, "rain_size=", 10)) {
            rs_putenv("RECOMP_RAIN_SIZE", line + 10);
        } else if (!strncmp(line, "rain_speed=", 11)) {
            rs_putenv("RECOMP_RAIN_SPEED", line + 11);
        } else if (!strncmp(line, "texdump=", 8)) {
            ini_tdump = atoi(line + 8);
            if (ini_tdump < 0 || ini_tdump > 2)
                ini_tdump = 0;
            has_tdump = 1;
        } else if (!strncmp(line, "texmod=", 7)) {
            rs_putenv("RECOMP_TEXMOD", line + 7);
        } else if (!strncmp(line, "sounddump=", 10)) {
            ini_sdump = atoi(line + 10) != 0;
            has_sdump = 1;
        } else if (!strncmp(line, "cutscenes=", 10)) {
            ini_cut = !_stricmp(line + 10, "off") ? 2 : !_stricmp(line + 10, "play") ? 1 : 0;
        } else if (!strncmp(line, "fps=", 4)) {
            ini_fps = atoi(line + 4);
        } else if (!strncmp(line, "res=", 4)) {
            snprintf(ini_res, sizeof ini_res, "%s", line + 4);
            has_res = 1;
        } else if (!strncmp(line, "coop_fov1=", 10) || !strncmp(line, "coop_fov2=", 10)) {
            rs_coop_fov[line[8]-'1'] = coop_angle_limit(atoi(line+10));
        } else if (!strncmp(line, "coop_campaign=", 14)) {
            s_campaign_coop = atoi(line+14) != 0;
        } else if (!strncmp(line, "coop_names=", 11)) {
            g_coop_names = atoi(line+11) != 0;
        } else if (!strncmp(line, "split_pads=", 11)) {
            rs_putenv("RECOMP_SPLIT_PADS", line + 11);
        } else if (!strncmp(line, "fullscreen=", 11)) {
            ini_full = atoi(line + 11) != 0;
        } else if (!strncmp(line, "fog=", 4)) {
            rs_putenv("RECOMP_FOG_MULT", line + 4);
        } else if (!strncmp(line, "aniso=", 6)) {
            int a = atoi(line + 6);
            g_gpu_aniso = a == 2 || a == 4 || a == 8 || a == 16 ? a : 1;
        } else if (!strncmp(line, "auto_aim=", 9)) {
            g_auto_aim = atoi(line + 9) != 0;
        } else if (!strncmp(line, "fxaa=", 5)) {
            g_gpu_fxaa = atoi(line + 5) != 0;
        } else if (!strncmp(line, "lens_flare=", 11)) {
            int a = atoi(line + 11);
            g_light_fx[0] = a < 0 ? 0 : a > 200 ? 200 : a;
        } else if (!strncmp(line, "light_bloom=", 12)) {
            int a = atoi(line + 12);
            g_light_fx[1] = a < 0 ? 0 : a > 100 ? 100 : a;
        } else if (!strncmp(line, "starburst=", 10)) {
            int a = atoi(line + 10);
            g_light_fx[2] = a < 0 ? 0 : a > 200 ? 200 : a;
        } else if (!strncmp(line, "lens_dirt=", 10)) {
            int a = atoi(line + 10);
            g_light_fx[3] = a < 0 ? 0 : a > 200 ? 200 : a;
        } else if (!strncmp(line, "light_dazzle=", 13)) {
            int a = atoi(line + 13);
            g_light_fx[4] = a < 0 ? 0 : a > 200 ? 200 : a;
        } else if (!strncmp(line, "grade_gamma=", 12)) {
            int a = atoi(line + 12);
            g_gpu_gamma = a < 0 ? 0 : a > 100 ? 100 : a;
        } else if (!strncmp(line, "grade_contrast=", 15)) {
            int a = atoi(line + 15);
            g_gpu_contrast = a < 0 ? 0 : a > 100 ? 100 : a;
        } else if (!strncmp(line, "grade_brightness=", 17)) {
            int a = atoi(line + 17);
            g_gpu_brightness = a < 0 ? 0 : a > 100 ? 100 : a;
        } else if (!strncmp(line, "grade_saturation=", 17)) {
            int a = atoi(line + 17);
            g_gpu_saturation = a < 0 ? 0 : a > 100 ? 100 : a;
        } else if (!strncmp(line, "parallax=", 9)) {
            int a = atoi(line + 9);
            g_gpu_parallax = a < 0 ? 0 : a > 3 ? 3 : a;
        } else if (!strncmp(line, "ao=", 3)) {
            int a = atoi(line + 3);
            g_gpu_ao = a < 0 ? 0 : a > 3 ? 3 : a;
        } else if (!strncmp(line, "explosion_light=", 16)) {
            int a = atoi(line + 16);
            g_gpu_xl = a < 0 ? 0 : a > 3 ? 3 : a;
        } else if (!strncmp(line, "contact_shadows=", 16)) {
            int a = atoi(line + 16);
            g_gpu_cs = a < 0 ? 0 : a > 3 ? 3 : a;
        } else if (!strncmp(line, "surface_shine=", 14)) {
            int a = atoi(line + 14);
            g_gpu_spec = a < 0 ? 0 : a > 3 ? 3 : a;
        } else if (!strncmp(line, "sky=", 4)) {
            int a = atoi(line + 4);
            g_gpu_sky = a < 0 ? 0 : a > 0 ? 1 : a;
        } else if (!strncmp(line, "sky_planes=", 11)) {
            int a = atoi(line + 11);
            g_gpu_planes = a < 0 ? 0 : a > 3 ? 3 : a;
        } else if (!strncmp(line, "sky_planes_volume=", 18)) {
            int a = atoi(line + 18);
            g_planes_vol = a < 0 ? 0 : a > 150 ? 150 : a;
        } else if (!strncmp(line, "motion_blur=", 12)) {
            int a = atoi(line + 12);
            g_gpu_mb = a < 0 ? 0 : a > 4 ? 4 : a;
        } else if (!strncmp(line, "screen_filter=", 14)) {
            int a = atoi(line + 14);
            g_gpu_filter = a < 0 ? 0 : a >= sf_mode_count() ? 0 : a;
        } else if (!strncmp(line, "screen_filter_strength=", 23)) {
            int a = atoi(line + 23);
            g_gpu_filter_str = a < 0 ? 0 : a > 2 ? 2 : a;
        } else if (!strncmp(line, "squad_marker=", 13)) {
            int on = 1, sh = 0, sz = 100, op = 100, c = 0;
            sscanf(line + 13, "%d,%d,%d,%d,%d", &on, &sh, &sz, &op, &c);
            g_sqm_on = on != 0;
            g_sqm_shape = sh < 0 || sh > 3 ? 0 : sh;
            g_sqm_size = sz < 50 ? 50 : sz > 150 ? 150 : sz;
            g_sqm_op = op < 20 ? 20 : op > 100 ? 100 : op;
            g_sqm_col = c < 0 || c > 4 ? 0 : c;
        } else if (!strncmp(line, "widescreen=", 11)) {          /* written by the launcher; the ini wins over the environment */
            rs_putenv("RECOMP_WIDESCREEN", atoi(line + 11) ? "1" : "0");
        } else if (!strncmp(line, "aspect=", 7)) {              /* ultrawide: "21:9", "2.37", "auto" or "16:9" (off); the ini wins */
            rs_putenv("RECOMP_ASPECT", line + 7);
        } else if (!strncmp(line, "mkb=", 4)) {
            rs_putenv("RECOMP_MKB", atoi(line + 4) ? "1" : "0");
        } else if (!strncmp(line, "pin_game=", 9)) {
            rs_putenv("RECOMP_PIN_GAME", line + 9);
        } else if (!strncmp(line, "audio_host=", 11)) {
            rs_putenv("RECOMP_AUDIO_HOST", atoi(line + 11) ? "1" : "0");
        }
    }
    if (f)
        fclose(f);

    /* What the play_*.bat files set, as defaults for a plain double-click on the exe: used only where
     * neither the ini nor the environment has a value. */
    {
        static const char *const k_def[][2] = {
            { "RECOMP_FOV", "90" }, { "RECOMP_DRAW_MULT", "2" }, { "RECOMP_FOG_MULT", "2" },
            { "RECOMP_PIN_GAME", "2" }, { "RECOMP_SMALL_CAP", "0" }, { "RECOMP_SKIP_RT_WAIT", "1" },
            { "RECOMP_FLUSH_AHEAD", "2097152" }, { "RECOMP_PUSHBUF_KB", "2048" }, { "RECOMP_FOV_BLEND_MS", "160" },
            { "RECOMP_WIDESCREEN", "1" }, { "RECOMP_MKB", "1" }, { "RECOMP_NO_RECOIL", "0" },
            { "RECOMP_FULLSCREEN", "1" }, { "RECOMP_GPU_RES", "1920x1080" },
        };
        size_t di;
        extern int g_proton_pacing;
        /* Leave CPU placement to the host scheduler unless explicitly configured. */
        if (g_proton_pacing && !getenv("RECOMP_PIN_GAME"))
            rs_putenv("RECOMP_PIN_GAME", "0");
        for (di = 0; di < sizeof k_def / sizeof k_def[0]; di++)
            if (!getenv(k_def[di][0]))
                rs_putenv(k_def[di][0], k_def[di][1]);
    }

    if (s_has_super >= 0)
        rs_putenv("RECOMP_NO_RECOIL", s_has_super ? "1" : "0");
    if (ini_cut < 0) {                /* no ini choice: RECOMP_SKIP_MOVIES=1 still means "never show" */
        e = getenv("RECOMP_SKIP_MOVIES");
        ini_cut = e && *e == '1' ? 2 : 0;
    }
    game_cutscene_mode_set(ini_cut);
    if (has_tdump) {                  /* the ini decides, both ways (an old "only ON" rule left it on after the menu turned it off) */
        rs_putenv("RECOMP_TEX_DUMP", ini_tdump ? "tex_dump" : "");
        rs_putenv("RECOMP_TEX_DUMP_FMT", ini_tdump == 2 ? "dds" : "png");
    }
    if (has_sdump)
        rs_putenv("RECOMP_SND_DUMP", ini_sdump ? "sound_dump" : "");
    e = getenv("RECOMP_SND_DUMP");
    s_sdump = s_sdump_run = e && *e && *e != '0';
    e = getenv("RECOMP_TEX_DUMP");
    s_tdump = s_tdump_run = e && *e && *e != '0'
                          ? (getenv("RECOMP_TEX_DUMP_FMT") && !_stricmp(getenv("RECOMP_TEX_DUMP_FMT"), "dds") ? 2 : 1)
                          : 0;
    if (ini_fps <= 0 && !getenv("RECOMP_FPS") && !getenv("RECOMP_60FPS"))
        ini_fps = 60;                 /* nothing chosen anywhere: the steady 60 */
    if (ini_fps > 0) {
        if (ini_fps > 60) {
            char b[16];
            snprintf(b, sizeof b, "%d", ini_fps);
            rs_putenv("RECOMP_FPS", b);
            rs_putenv("RECOMP_60FPS", "");
        } else if (ini_fps == 60) {
            rs_putenv("RECOMP_FPS", "");
            rs_putenv("RECOMP_60FPS", "1");
        } else {
            rs_putenv("RECOMP_FPS", "");
            rs_putenv("RECOMP_60FPS", "");
        }
    }
    if (has_res)
        rs_putenv("RECOMP_GPU_RES", ini_res);
    if (ini_full >= 0)
        rs_putenv("RECOMP_FULLSCREEN", ini_full ? "1" : "0");
    if (ini_lang[0])                  /* the ini wins over a launcher's RECOMP_LANGUAGE */
        rs_putenv("RECOMP_LANGUAGE", !_stricmp(ini_lang, "english") ? "" : ini_lang);
    e = getenv("RECOMP_LANGUAGE");
    s_lang = 0;
    if (e && *e) {
        int li;
        for (li = 1; li < s_lang_n; li++)
            if (!_stricmp(s_lang_list[li], e))
                s_lang = li;
    }
    s_lang_run = s_lang;
    {   /* the menu's own language: the ini's choice, else the game's language when its pack has a menu file */
        int li, want = -1;
        char path[96];
        for (li = 1; li < s_lang_n && s_mlang_n < RS_MAXLANG; li++) {
            FILE *mf;
            snprintf(path, sizeof path, "languages\\%s\\recomp_menu.txt", s_lang_list[li]);
            mf = fopen(path, "rb");
            if (mf) {
                fclose(mf);
                snprintf(s_mlang_list[s_mlang_n++], sizeof s_mlang_list[0], "%s", s_lang_list[li]);
            }
        }
        if (ini_mlang[0]) {
            want = 0;
            for (li = 1; li < s_mlang_n; li++)
                if (!_stricmp(s_mlang_list[li], ini_mlang))
                    want = li;
        } else {
            want = 0;
            for (li = 1; li < s_mlang_n; li++)
                if (li && !_stricmp(s_mlang_list[li], s_lang_list[s_lang]))
                    want = li;
        }
        rs_load_menu(want);
    }

    /* what this run starts with, from the environment as it now stands */
    e = getenv("RECOMP_FPS");
    if (e && atoi(e) > 60)
        s_fps = rs_list_fps(atoi(e));
    else {
        const char *s6 = getenv("RECOMP_60FPS");
        s_fps = rs_list_fps(s6 && *s6 && *s6 != '0' ? 60 : 30);
    }
    s_res = rs_list_res(getenv("RECOMP_GPU_RES"));
    e = getenv("RECOMP_FULLSCREEN");
    s_full = e && *e && *e != '0';
    s_fps_run = s_fps;
    s_res_run = s_res;
    s_full_run = s_full;
    {   /* aspect ratio, from RECOMP_WIDESCREEN / RECOMP_ASPECT (the ini lines already went through rs_putenv) */
        const char *ws = getenv("RECOMP_WIDESCREEN"), *as = getenv("RECOMP_ASPECT");
        float a = 0.0f, w, h;
        s_asp_env[0] = 0;
        if (ws && *ws == '0')
            s_asp = 0;
        else if (as && !_stricmp(as, "auto"))
            s_asp = 3;
        else {
            if (as && *as) {
                if (sscanf(as, "%f:%f", &w, &h) == 2 && h > 0.0f)
                    a = w / h;
                else
                    a = (float)atof(as);
            }
            s_asp = a>1.599f && a<1.601f ? 4 : a < 1.8f ? 1 : 2;               /* any wider shape shows as 21:9 (a custom value is kept while the row is untouched) */
            if (s_asp > 1 && as && strlen(as) < sizeof s_asp_env)
                snprintf(s_asp_env, sizeof s_asp_env, "%s", as);
        }
        s_asp_run = s_asp;
    }
    e = getenv("RECOMP_SPLIT_PADS");
    s_split = e && *e && *e != '0';
    s_split_run = s_split;
    s_campaign_coop_run = s_campaign_coop;
    if (s_campaign_coop_run) {
        for (size_t i=0; i<sizeof coop_launch/sizeof coop_launch[0]; ++i) {
            _dupenv_s(&coop_launch[i].prior, NULL, coop_launch[i].key);
            rs_putenv(coop_launch[i].key, coop_launch[i].value);
        }
    }
}

static int s_page;                   /* 0 the settings, 1 the controls */
static int s_csel, s_ctop, s_ccol;   /* controls page: row, first visible row, 0 keyboard / 1 gamepad */
static HWND s_hwnd;
extern int netplay_active, netplay_player;
extern int netplay_key(unsigned vk);
extern int netplay_disconnected(void);
extern void netplay_retry(void);
static HWND s_catch;                 /* window mode: a near-invisible window under the panel that closes it on a click outside */

/* ---- the rows --------------------------------------------------------------- */

typedef struct {
    const char *name;
    const char *tag;
    void (*text)(char *out, size_t n);
    void (*adj)(int dir);
    int  (*pending)(void);
    int  (*enabled)(void);      /* NULL = always; 0 = the row is greyed out and does not change */
    const char *off;            /* the note shown instead of the tag while the row is greyed out */
    void (*swatch)(int rgb[3]); /* NULL = no colour square; else the square beside the value shows this colour */
    void (*thumb)(HDC dc, const RECT *box, int sel);   /* NULL = none; else a small picture of the choice is drawn beside the value */
    int  (*vis)(void);          /* NULL = always listed; 0 = the row is not listed at all (a sub-row of another row's choice) */
    void (*reset)(void);        /* NULL = none; else a [ Default ] button at the far end of the row sets the value back */
    int  (*is_def)(void);       /* with reset: 1 while the value already is the default (the button is dimmed) */
} RsRow;

static void t_hitst(char *o, size_t n) { snprintf(o, n, "%s", game_hitstyle_name(game_hitstyle_get())); }
static void t_hmst(char *o, size_t n) { snprintf(o, n, "%s", game_hmstyle_name(game_hmstyle_get())); }
static void a_hmst(int d)              { int c = game_hmstyle_count(); game_hmstyle_set((game_hmstyle_get() + d + c) % c); }
static void t_hmop(char *o, size_t n) { snprintf(o, n, "%d%%", game_hmstyle_opacity_get()); }
static void a_hmop(int d)              { game_hmstyle_opacity_set(game_hmstyle_opacity_get() + 10 * d); }
static void t_xhsy(char *o, size_t n) { snprintf(o, n, "%s", game_xhstyle_sys_name(game_xhstyle_sys_get())); }
static void a_xhsy(int d)              { game_xhstyle_sys_set((game_xhstyle_sys_get() + d + 3) % 3); }
static int  v_xh(void)                 { return game_xhstyle_sys_get() > 0; }       /* the crosshair's sub-rows: listed once a system is chosen */
static int  v_xhfree(void)             { return game_xhstyle_sys_get() == 2; }      /* only the free overlay: size and colours */
static void t_xhst(char *o, size_t n) { snprintf(o, n, "%s", game_xhstyle_name(game_xhstyle_get())); }
static void a_xhst(int d)              { int c = game_xhstyle_count(); game_xhstyle_set((game_xhstyle_get() + d + c) % c); }
static void t_xhsz(char *o, size_t n) { snprintf(o, n, "%d%%", game_xhstyle_size_get()); }
static void a_xhsz(int d)              { int v = game_xhstyle_size_get(); game_xhstyle_size_set(v + (d > 0 ? (v >= 200 ? 50 : 10) : -(v > 200 ? 50 : 10))); }   /* 10% steps up to 200%, 50% steps above (max 800%) */
static void t_xhop(char *o, size_t n) { snprintf(o, n, "%d%%", game_xhstyle_opacity_get()); }
static void a_xhop(int d)              { game_xhstyle_opacity_set(game_xhstyle_opacity_get() + 10 * d); }
static void t_xhdt(char *o, size_t n) { snprintf(o, n, "%s", game_xhstyle_dot_get() ? "On" : "Off"); }
static void a_xhdt(int d)              { (void)d; game_xhstyle_dot_set(!game_xhstyle_dot_get()); }
static void t_xhlc(char *o, size_t n) { snprintf(o, n, "%s", game_xhstyle_color_name(game_xhstyle_color_get(0))); }
static void a_xhlc(int d)              { int c = game_xhstyle_color_count(); game_xhstyle_color_set(0, (game_xhstyle_color_get(0) + d + c) % c); }
static void t_xhdc(char *o, size_t n) { snprintf(o, n, "%s", game_xhstyle_color_name(game_xhstyle_color_get(1))); }
static void a_xhdc(int d)              { int c = game_xhstyle_color_count(); game_xhstyle_color_set(1, (game_xhstyle_color_get(1) + d + c) % c); }
static void t_mcur(char *o, size_t n) { snprintf(o, n, "%s", game_cursorstyle_name(game_cursorstyle_get())); }
static void a_mcur(int d)              { int c = game_cursorstyle_count(); game_cursorstyle_set((game_cursorstyle_get() + d + c) % c); }
static void t_hitop(char *o, size_t n) { snprintf(o, n, "%d%%", game_hitstyle_opacity_get()); }
static void a_hitop(int d)             { game_hitstyle_opacity_set(game_hitstyle_opacity_get() + 10 * d); }
static void a_hitst(int d)             { int c = game_hitstyle_count(); game_hitstyle_set((game_hitstyle_get() + d + c) % c); }

static void t_fov(char *o, size_t n)  { snprintf(o, n, "%d\xC2\xB0", (int)(game_fov_get() + 0.5f)); }
static void a_fov(int d)              { game_fov_set(game_fov_get() + 5.0f * (float)d); }
static void t_adsfov(char *o, size_t n) { snprintf(o, n, "%d\xC2\xB0", (int)(game_ads_fov_get() + 0.5f)); }
static void a_adsfov(int d)           { game_ads_fov_set(game_ads_fov_get() + 5.0f * (float)d); }
static void t_draw(char *o, size_t n) { snprintf(o, n, "x%.1f", game_draw_get()); }
static void a_draw(int d)             { game_draw_set(game_draw_get() + 0.5f * (float)d); }
static void t_lod(char *o, size_t n)  { snprintf(o, n, "%s", game_lod_name(game_lod_get())); }
static void a_lod(int d)              { game_lod_set(game_lod_get() + d); }
static void t_fire(char *o, size_t n) { snprintf(o, n, "%s", game_fire_name(game_fire_get())); }
static void a_fire(int d)             { game_fire_set(game_fire_get() + d); }
static void t_acc(char *o, size_t n)  { snprintf(o, n, "%s", game_super_accuracy_get() ? "On" : "Off"); }
static void a_acc(int d)              { (void)d; game_super_accuracy_set(!game_super_accuracy_get()); if (game_super_accuracy_get()) game_recoil_set(0); }
static void t_blood(char *o, size_t n) { snprintf(o, n, "%s", game_blood_name(game_blood_get())); }
static void a_blood(int d)            { game_blood_set((game_blood_get() + d + 4) % 4); }
static void t_expsz(char *o, size_t n) { snprintf(o, n, "%s", game_expsize_name(game_expsize_get())); }
static void a_expsz(int d)            { game_expsize_set((game_expsize_get() + d + 5) % 5); }
static void t_asb(char *o, size_t n)  { snprintf(o, n, "%s", game_asblast_name(game_asblast_get())); }
static void a_asb(int d)              { game_asblast_set((game_asblast_get() + d + 7) % 7); }
static void t_bcol(char *o, size_t n) { snprintf(o, n, "%s", game_blood_color_name(game_blood_color_get())); }
static void a_bcol(int d)             { game_blood_color_set((game_blood_color_get() + d + 4) % 4); }
static int  blood_is_custom(void)     { return game_blood_color_get() == 3 || game_blood_style_get() >= 2; }   /* 3 = Custom; Blood style 3D always follows hue / saturation / brightness */
static void t_bhue(char *o, size_t n) { snprintf(o, n, "%d\xC2\xB0", game_blood_hue_get()); }
static void a_bhue(int d)             { game_blood_hue_set(game_blood_hue_get() + 10 * d); }
static void t_bsat(char *o, size_t n) { snprintf(o, n, "%d%%", game_blood_sat_get()); }
static void a_bsat(int d)             { game_blood_sat_set(game_blood_sat_get() + 5 * d); }
static void t_bbri(char *o, size_t n) { snprintf(o, n, "%d%%", game_blood_bright_get()); }
static void a_bbri(int d)             { game_blood_bright_set(game_blood_bright_get() + 5 * d); }
static void sw_blood(int rgb[3])      { game_blood_custom_rgb(rgb); }
static void t_btime(char *o, size_t n)
{
    float s = game_blood_time_seconds();
    if (s <= 0.0f)
        snprintf(o, n, "Auto");
    else
        snprintf(o, n, "%g s", (double)s);
}
static void a_btime(int d)            { game_blood_time_set((game_blood_time_get() + d + 9) % 9); }
static int  puff_is_on(void)          { return game_blood_style_get() >= 2; }
static void t_pamt(char *o, size_t n)
{
    static const char *const k_n[6] = { "Very low", "Low", "Normal", "More", "Lots", "Extreme" };
    snprintf(o, n, "%s", k_n[blood_puff_opt_get(0)]);
}
static void a_pamt(int d)   { int m = blood_puff_opt_max(0) + 1; blood_puff_opt_set(0, (blood_puff_opt_get(0) + d + m) % m); }
static void t_psize(char *o, size_t n)
{
    static const char *const k_n[5] = { "x0.5", "x0.75", "Normal", "x1.5", "x2" };
    snprintf(o, n, "%s", k_n[blood_puff_opt_get(1)]);
}
static void a_psize(int d)  { int m = blood_puff_opt_max(1) + 1; blood_puff_opt_set(1, (blood_puff_opt_get(1) + d + m) % m); }
static void t_ppat(char *o, size_t n)
{
    static const char *const k_n[4] = { "Random", "Burst", "Jet", "Fan" };
    snprintf(o, n, "%s", k_n[blood_puff_opt_get(2)]);
}
static void a_ppat(int d)   { int m = blood_puff_opt_max(2) + 1; blood_puff_opt_set(2, (blood_puff_opt_get(2) + d + m) % m); }
static void t_pjet(char *o, size_t n)
{
    static const char *const k_n[4] = { "Off", "Short", "Normal", "Long" };
    snprintf(o, n, "%s", k_n[blood_puff_opt_get(3)]);
}
static void a_pjet(int d)   { int m = blood_puff_opt_max(3) + 1; blood_puff_opt_set(3, (blood_puff_opt_get(3) + d + m) % m); }
static void t_bstyle(char *o, size_t n) { int s = game_blood_style_get(); snprintf(o, n, "%s", s == 3 ? "Blood mist" : s == 2 ? "3D" : "Game"); }
static void a_bstyle(int d)             { static const int k[3] = { 0, 2, 3 }; int s = game_blood_style_get(), i = s == 3 ? 2 : s == 2 ? 1 : 0; game_blood_style_set(k[(i + d + 3) % 3]); }
static void t_c60(char *o, size_t n) { snprintf(o, n, "%s", game_corpse60_get() ? "On" : "Off"); }
static void a_c60(int d)             { (void)d; game_corpse60_set(!game_corpse60_get()); }
static const int k_keep[7] = { 0, 6, 10, 20, 30, 50, 100 };   /* + the 8th value, game_keep_max() = "Unlimited" */
static void t_keep(char *o, size_t n)
{
    int c = game_keep_get();
    if (c <= 0)
        snprintf(o, n, "Off");
    else if (c >= game_keep_max())
        snprintf(o, n, "Unlimited");
    else
        snprintf(o, n, "%d", c);
}
static void a_keep(int d)
{
    int c = game_keep_get(), i, best = 0;
    for (i = 0; i < 7; i++)
        if (k_keep[i] <= c)
            best = i;
    if (c >= game_keep_max())
        best = 7;
    best = (best + d + 8) % 8;
    game_keep_set(best == 7 ? game_keep_max() : k_keep[best]);
}
static void t_sblood(char *o, size_t n)
{
    static const char *const k_n[4] = { "Off", "Low", "Normal", "High" };
    snprintf(o, n, "%s", k_n[recomp_screenfx_get(0) & 3]);
}
static void a_sblood(int d)           { recomp_screenfx_set(0, (recomp_screenfx_get(0) + d + 4) % 4); }
static void t_stain(char *o, size_t n)
{
    static const char *const k_n[4] = { "Off", "Low", "Normal", "High" };
    snprintf(o, n, "%s", k_n[game_stain_get() & 3]);
}
static void a_stain(int d)            { game_stain_set((game_stain_get() + d + 4) % 4); }
static const unsigned k_stnodes[7] = { 100, 320, 600, 1000, 1500, 3000, 5000 };
static void t_stnodes(char *o, size_t n)
{
    snprintf(o, n, "%u", game_stain_nodes());
}
static void a_stnodes(int d)
{
    unsigned c = game_stain_nodes();
    int i, best = 0;
    for (i = 0; i < 7; i++)
        if (k_stnodes[i] <= c)
            best = i;
    game_stain_nodes_set(k_stnodes[(best + d + 7) % 7]);
}
static void t_sdirt(char *o, size_t n)
{
    static const char *const k_n[4] = { "Off", "Low", "Normal", "High" };
    snprintf(o, n, "%s", k_n[recomp_screenfx_get(1) & 3]);
}
static void a_sdirt(int d)            { recomp_screenfx_set(1, (recomp_screenfx_get(1) + d + 4) % 4); }
static void t_srain(char *o, size_t n)
{
    static const char *const k_n[4] = { "Off", "Low", "Normal", "High" };
    snprintf(o, n, "%s", k_n[recomp_screenfx_get(2) & 3]);
}
static void a_srain(int d)            { recomp_screenfx_set(2, (recomp_screenfx_get(2) + d + 4) % 4); }
static void t_srainst(char *o, size_t n) { snprintf(o, n, "%s", recomp_screenfx_rain_style_get() ? "Water lens" : "Classic drops"); }
static void a_srainst(int d)          { (void)d; recomp_screenfx_rain_style(!recomp_screenfx_rain_style_get()); }
static void lens_set_both(int i, int v) { lens_water_param_set(i, v); if (i < 9) wpn_water_param_set(i, v); }
#define LENS_ROW(nm, idx) \
    static void t_##nm(char *o, size_t n) { snprintf(o, n, "%d", lens_water_param_get(idx)); } \
    static void a_##nm(int d) { int v = lens_water_param_get(idx) + d; lens_set_both(idx, v < 0 ? 0 : v > 10 ? 10 : v); }
LENS_ROW(lsize, 0)
LENS_ROW(lamt, 1)
LENS_ROW(lspd, 2)
LENS_ROW(lbend, 3)
LENS_ROW(lmist, 5)
LENS_ROW(lhi, 6)
LENS_ROW(ledge, 7)
LENS_ROW(lshad, 8)
LENS_ROW(lfog, 9)
LENS_ROW(lwidth, 10)
LENS_ROW(lblur, 11)
static void t_lcirc(char *o, size_t n) { int v = lens_water_param_get(4); if (v) snprintf(o, n, "%d", v); else snprintf(o, n, "Off"); }
static void a_lcirc(int d) { lens_water_param_set(4, lens_water_param_get(4) + d); }
static void t_ramount(char *o, size_t n) { snprintf(o, n, "%s", game_rain_cfg_name(0, game_rain_cfg_get(0))); }
static void t_snow(char *o, size_t n) {
    static const char *names[] = {"Off","1 Flurries","2 Light","3 Moderate","4 Heavy","5 Storm","6 Blizzard","7 Whiteout","8 Dynamic"};
    snprintf(o,n,"%s",names[snow_level]);
}
static void a_snow(int d) { snow_level = (snow_level + d + 9) % 9; }
static void a_ramount(int d)          { game_rain_cfg_set(0, (game_rain_cfg_get(0) + d + 4) % 4); }
static void t_rsize(char *o, size_t n)   { snprintf(o, n, "%s", game_rain_cfg_name(1, game_rain_cfg_get(1))); }
static void a_rsize(int d)            { game_rain_cfg_set(1, (game_rain_cfg_get(1) + d + 4) % 4); }
static void t_rspeed(char *o, size_t n)  { snprintf(o, n, "%s", game_rain_cfg_name(2, game_rain_cfg_get(2))); }
static void a_rspeed(int d)           { game_rain_cfg_set(2, (game_rain_cfg_get(2) + d + 4) % 4); }
static void t_stbar(char *o, size_t n) { int m = game_stambar_get(); snprintf(o, n, "%s", m == 2 ? "Sprint only" : m == 1 ? "Show" : "Hide"); }
static void a_stbar(int d)            { game_stambar_set((game_stambar_get() + (d < 0 ? 2 : 1)) % 3); }
static void t_stbst(char *o, size_t n) { snprintf(o, n, "%s", game_stamstyle_get() ? "Ring" : "Capsule"); }
static void a_stbst(int d)            { (void)d; game_stamstyle_set(!game_stamstyle_get()); }
static void t_scwalk(char *o, size_t n) { snprintf(o, n, "%s", game_scopewalk_get() ? "On" : "Off"); }
static void a_scwalk(int d)            { (void)d; game_scopewalk_set(!game_scopewalk_get()); }
static void t_slide(char *o, size_t n) { snprintf(o, n, "%s", game_slide_get() ? "On" : "Off"); }
static void a_slide(int d)            { (void)d; game_slide_set(!game_slide_get()); }
static void t_aimrel(char *o, size_t n) { snprintf(o, n, "%s", g_mkb_aimreload_on ? "On" : "Off"); }
static void a_aimrel(int d)            { (void)d; g_mkb_aimreload_set = !g_mkb_aimreload_on; g_mkb_aimreload_on = !g_mkb_aimreload_on; }
static void t_manrel(char *o, size_t n) { snprintf(o, n, "%s", game_manreload_get() ? "On" : "Off"); }
static void a_manrel(int d)             { (void)d; game_manreload_set(!game_manreload_get()); }
static void t_armor(char *o, size_t n) { snprintf(o, n, "%s", game_armor_get() ? "On" : "Off"); }
static void a_armor(int d)             { (void)d; game_armor_set(!game_armor_get()); }
static void t_aasst(char *o, size_t n) { int v = game_aimassist_get(); if (v < 2) snprintf(o, n, "%s", v ? "On" : "Off"); else snprintf(o, n, "x%d", v + 1); }
static void a_aasst(int d)             { game_aimassist_set((game_aimassist_get() + (d < 0 ? 9 : 1)) % 10); }
static void t_weight(char *o, size_t n)
{
    int m = game_weight_get();
    snprintf(o, n, "%s", m == 3 ? "Realistic" : m == 2 ? "Normal" : m == 1 ? "Light" : "Off");
}
static void a_weight(int d)            { game_weight_set((game_weight_get() + (d < 0 ? 3 : 1)) % 4); }
static void t_manim(char *o, size_t n) { int m = game_menuanim_get(); snprintf(o, n, "%s", m == 2 ? "Instant" : m == 1 ? "Fast" : "Original"); }
static void a_manim(int d)             { game_menuanim_set((game_menuanim_get() + (d < 0 ? 2 : 1)) % 3); }
static void t_pauf(char *o, size_t n)  { snprintf(o, n, "%s", game_pauseunf_get() ? "On" : "Off"); }
static void a_pauf(int d)              { (void)d; game_pauseunf_set(!game_pauseunf_get()); }
static void t_heal(char *o, size_t n)  { snprintf(o, n, "%s", game_heal_get() ? "On" : "Off"); }
static void a_heal(int d)              { (void)d; game_heal_set(!game_heal_get()); }
static void t_smoke(char *o, size_t n) { snprintf(o, n, "%s", game_smoke_get() ? "On" : "Off"); }
static void a_smoke(int d)             { (void)d; game_smoke_set(!game_smoke_get()); }
static void t_killcam(char *o, size_t n)
{
    static const char *const k_n[3] = { "Off", "Long shots", "Every kill" };
    snprintf(o, n, "%s", k_n[game_killcam_get() % 3]);
}
static void a_killcam(int d)           { game_killcam_set((game_killcam_get() + d + 3) % 3); }
static int  killcam_is_on(void)        { return game_killcam_get() > 0; }
static void t_deadeye(char *o, size_t n) { snprintf(o, n, "%s", game_deadeye_get() ? "Dead Eye" : "Normal"); }
static void a_deadeye(int d)           { (void)d; game_deadeye_set(!game_deadeye_get()); }
static void t_meleeqte(char *o, size_t n) { snprintf(o, n, "%s", game_meleeqte_get() ? "On" : "Off"); }
static void a_meleeqte(int d)          { (void)d; game_meleeqte_set(!game_meleeqte_get()); }
static void t_kcchance(char *o, size_t n) { snprintf(o, n, "%d%%", game_killcamchance_get()); }
static void a_kcchance(int d)          { int v = game_killcamchance_get() / 10 + (d < 0 ? -1 : 1); game_killcamchance_set((v < 1 ? 10 : v > 10 ? 1 : v) * 10); }
static void t_hregen(char *o, size_t n) { snprintf(o, n, "%s", game_health_regen_get() ? "On" : "Off"); }
static void a_hregen(int d)            { (void)d; game_health_regen_set(!game_health_regen_get()); }
static void t_grtm(char *o, size_t n) { snprintf(o, n, "%s", game_grentm_get() ? "Show" : "Hide"); }
static void a_grtm(int d)             { (void)d; game_grentm_set(!game_grentm_get()); }
static void t_rain(char *o, size_t n) { snprintf(o, n, "%s", game_rain_on_get() ? "On" : "Off"); }
static void a_rain(int d)             { (void)d; game_rain_on_set(!game_rain_on_get()); }
static int  wrain_is_on(void)         { return game_weapondirt_get(2) > 0; }
static int  rain_is_on(void)          { return game_rain_on_get(); }
static void t_ecnt(char *o, size_t n)  { if (game_ec_get() <= 1) snprintf(o, n, "Off"); else snprintf(o, n, "x%d", game_ec_get()); }
static void a_ecnt(int d)              { game_ec_set((game_ec_get() - 1 + d + 5) % 5 + 1); }
static void t_hh0(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(0) ? "Hide" : "Show"); }
static void a_hh0(int d) { (void)d; hudhide_set(0, !hudhide_get(0)); }
static void t_hh1(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(1) ? "Hide" : "Show"); }
static void a_hh1(int d) { (void)d; hudhide_set(1, !hudhide_get(1)); }
static void t_hh2(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(2) ? "Hide" : "Show"); }
static void a_hh2(int d) { (void)d; hudhide_set(2, !hudhide_get(2)); }
static void t_hh3(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(3) ? "Hide" : "Show"); }
static void a_hh3(int d) { (void)d; hudhide_set(3, !hudhide_get(3)); }
static void t_hh4(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(4) ? "Hide" : "Show"); }
static void a_hh4(int d) { (void)d; hudhide_set(4, !hudhide_get(4)); }
static void t_hh5(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(5) ? "Hide" : "Show"); }
static void a_hh5(int d) { (void)d; hudhide_set(5, !hudhide_get(5)); }
static void t_hh6(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(6) ? "Hide" : "Show"); }
static void a_hh6(int d) { (void)d; hudhide_set(6, !hudhide_get(6)); }
static void t_hh7(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(7) ? "Hide" : "Show"); }
static void a_hh7(int d) { (void)d; hudhide_set(7, !hudhide_get(7)); }
static void t_hh8(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(8) ? "Hide" : "Show"); }
static void a_hh8(int d) { (void)d; hudhide_set(8, !hudhide_get(8)); }
static void t_hh9(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(9) ? "Hide" : "Show"); }
static void a_hh9(int d) { (void)d; hudhide_set(9, !hudhide_get(9)); }
static void t_hh10(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(10) ? "Hide" : "Show"); }
static void a_hh10(int d) { (void)d; hudhide_set(10, !hudhide_get(10)); }
static void t_hh11(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(11) ? "Hide" : "Show"); }
static void a_hh11(int d) { (void)d; hudhide_set(11, !hudhide_get(11)); }
static void t_hh12(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(12) ? "Hide" : "Show"); }
static void a_hh12(int d) { (void)d; hudhide_set(12, !hudhide_get(12)); }
static void t_hh13(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(13) ? "Hide" : "Show"); }
static void a_hh13(int d) { (void)d; hudhide_set(13, !hudhide_get(13)); }
static void t_hh14(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(14) ? "Hide" : "Show"); }
static void a_hh14(int d) { (void)d; hudhide_set(14, !hudhide_get(14)); }
static void t_hh15(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(15) ? "Hide" : "Show"); }
static void a_hh15(int d) { (void)d; hudhide_set(15, !hudhide_get(15)); }
static void t_hh16(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(16) ? "Hide" : "Show"); }
static void a_hh16(int d) { (void)d; hudhide_set(16, !hudhide_get(16)); }
static void t_hh17(char *o, size_t n) { snprintf(o, n, "%s", hudhide_get(17) ? "Hide" : "Show"); }
static void a_hh17(int d) { (void)d; hudhide_set(17, !hudhide_get(17)); }
/* Customize HUD: one chosen element, its X / Y / size */
static void t_hed(char *o, size_t n) { snprintf(o, n, "Open"); }
static void a_hed(int d) { (void)d; s_page = 2; }
static int s_lsel;
static void t_lel(char *o, size_t n)   { snprintf(o, n, "%s", hudlay_label(s_lsel)); }
static void a_lel(int d)               { int c = hudlay_count(); s_lsel = (s_lsel + (d > 0 ? 1 : c - 1)) % c; }
static void t_lx(char *o, size_t n)    { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); snprintf(o, n, "%+d", x); }
static void a_lx(int d)                { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); hudlay_set(s_lsel, x + (d > 0 ? 4 : -4), y, p); }
static void t_ly(char *o, size_t n)    { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); snprintf(o, n, "%+d", y); }
static void a_ly(int d)                { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); hudlay_set(s_lsel, x, y + (d > 0 ? 4 : -4), p); }
static void t_lsz(char *o, size_t n)   { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); snprintf(o, n, "%d%%", p); }
static void a_lsz(int d)               { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); hudlay_set(s_lsel, x, y, p + (d > 0 ? 5 : -5)); }
static void t_lrst(char *o, size_t n)  { snprintf(o, n, "%s", "Press A / Enter"); }
static void a_lrst(int d)              { if (d > 0) hudlay_set(s_lsel, 0, 0, 100); }
static void a_lrsta(int d)             { if (d > 0) hudlay_reset_all(); }
static void t_frnd(char *o, size_t n)  { snprintf(o, n, "%s", game_friends_get() == 1 ? "Tough" : game_friends_get() == 2 ? "Weak" : "Normal"); }
static void a_frnd(int d)              { game_friends_set((game_friends_get() + d + 3) % 3); }
static void t_dmg(char *o, size_t n)   { snprintf(o, n, "%s", game_dmgmode_get() ? "Low damage" : "Normal"); }
static void a_dmg(int d)               { (void)d; game_dmgmode_set(!game_dmgmode_get()); }
static void t_hmark(char *o, size_t n) { snprintf(o, n, "%s", game_hitmark_get() ? "On" : "Off"); }
static void a_hmark(int d)             { (void)d; game_hitmark_set(!game_hitmark_get()); }
static void t_ffire(char *o, size_t n) { snprintf(o, n, "%s", game_ff_get() ? "On" : "Off"); }
static void a_ffire(int d)             { (void)d; game_ff_set(!game_ff_get()); }
static void t_unlock(char *o, size_t n) { snprintf(o, n, "%s", game_unlock_get() ? "On" : "Off"); }
static void a_unlock(int d)            { (void)d; game_unlock_set(!game_unlock_get()); }
static void t_cammo(char *o, size_t n) { snprintf(o, n, "%s", game_cheat_ammo_get() ? "On" : "Off"); }
static void a_cammo(int d)             { (void)d; game_cheat_ammo_set(!game_cheat_ammo_get()); }
static void t_cgod(char *o, size_t n)  { snprintf(o, n, "%s", game_cheat_god_get() ? "On" : "Off"); }
static void a_cgod(int d)              { (void)d; game_cheat_god_set(!game_cheat_god_get()); }
static void t_cshock(char *o, size_t n) { snprintf(o, n, "%s", game_cheat_noshock_get() ? "On" : "Off"); }
static void a_cshock(int d)             { (void)d; game_cheat_noshock_set(!game_cheat_noshock_get()); }
static void t_chud(char *o, size_t n)
{
    int m = game_cheat_nohud_get();
    snprintf(o, n, "%s", m == 2 ? "Auto" : m == 1 ? "Hide" : "Show");
}
static void a_chud(int d)               { game_cheat_nohud_set((game_cheat_nohud_get() + (d < 0 ? 2 : 1)) % 3); }
static void t_crally(char *o, size_t n) { snprintf(o, n, "%s", "Press A / Enter"); }
static void a_crally(int d)             { if (d > 0) game_cheat_rally_request(); }
static void a_cnem(int d)               { if (d > 0) game_cheat_nemesis_request(); }
static void t_autosw(char *o, size_t n)
{
    int m = game_autoswitch_get();
    snprintf(o, n, "%s", m == 2 ? "Out of ammo" : m == 1 ? "Empty magazine" : "Off");
}
static void a_autosw(int d)            { game_autoswitch_set((game_autoswitch_get() + (d < 0 ? 2 : 1)) % 3); }
static void t_egren(char *o, size_t n)
{
    static const char *k_n[4] = { "Off", "Low", "Medium", "High" };
    snprintf(o, n, "%s", k_n[game_egren_get() & 3]);
}
static void a_egren(int d)            { game_egren_set((game_egren_get() + (d < 0 ? 3 : 1)) % 4); }
static void t_egwarn(char *o, size_t n) { snprintf(o, n, "%s", game_egwarn_get() ? "Triangle" : "Off"); }
static void a_egwarn(int d)            { (void)d; game_egwarn_set(!game_egwarn_get()); }
static void t_pickup_glint(char *o, size_t n) { snprintf(o, n, "%s", g_pickup_glint ? "On" : "Off"); }
static void a_pickup_glint(int d) { (void)d; g_pickup_glint = !g_pickup_glint; }
static void t_gmac(char *o, size_t n)  { snprintf(o, n, "%s", mkb_gren_macro_get() ? "On" : "Off"); }
static void a_gmac(int d)              { (void)d; mkb_gren_macro_set(!mkb_gren_macro_get()); }
static void t_pain(char *o, size_t n)  { snprintf(o, n, "%s", game_pain_get() ? "On" : "Off"); }
static void a_pain(int d)              { (void)d; game_pain_set(!game_pain_get()); }
static int  pain_is_on(void)           { return game_pain_get(); }
static void t_echo(char *o, size_t n)  { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; snprintf(o, n, "%s", nm[apu_echo_get() & 3]); }
static void t_hps(char *o, size_t n)   { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; snprintf(o, n, "%s", nm[apu_surround_get() & 3]); }
static void a_hps(int d)               { apu_surround_set((apu_surround_get() + (d < 0 ? 3 : 1)) % 4); }
static void a_echo(int d)              { apu_echo_set((apu_echo_get() + (d < 0 ? 3 : 1)) % 4); }
static void t_whiz(char *o, size_t n)  { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; snprintf(o, n, "%s", nm[game_whiz_get() & 3]); }
static void a_whiz(int d)              { game_whiz_set((game_whiz_get() + (d < 0 ? 3 : 1)) % 4); }
static void t_ecls(int c, char *o, size_t n) { snprintf(o, n, "%d%%", apu_echo_cls_get(c)); }
static void a_ecls(int c, int d)       { apu_echo_cls_set(c, apu_echo_cls_get(c) + 10 * d); }
static void t_edia(char *o, size_t n)  { t_ecls(0, o, n); }
static void a_edia(int d)              { a_ecls(0, d); }
static void t_emus(char *o, size_t n)  { t_ecls(1, o, n); }
static void a_emus(int d)              { a_ecls(1, d); }
static void t_efx(char *o, size_t n)   { t_ecls(2, o, n); }
static void a_efx(int d)               { a_ecls(2, d); }
static int  echo_is_on(void)           { return apu_echo_get() > 0; }
static void t_painv(char *o, size_t n) { snprintf(o, n, "%d%%", game_painvol_get()); }
static void a_painv(int d)             { game_painvol_set(game_painvol_get() + 10 * d); }
static void t_holt(char *o, size_t n)  { snprintf(o, n, "%s", game_holt_get() ? "On" : "Off"); }
static void a_holt(int d)              { (void)d; game_holt_set(!game_holt_get()); }
static int  holt_is_on(void)           { return game_holt_get(); }
static void t_holtv(char *o, size_t n) { snprintf(o, n, "%d%%", game_holtvol_get()); }
static void a_holtv(int d)             { game_holtvol_set(game_holtvol_get() + 10 * d); }
static void t_airs(char *o, size_t n)  { snprintf(o, n, "%s", game_airstrike_get() ? "On" : "Off"); }
static void a_airs(int d)              { (void)d; game_airstrike_set(!game_airstrike_get()); }
static int  airs_is_on(void)           { return game_airstrike_get(); }
static void t_airst(char *o, size_t n) { snprintf(o, n, "%s", game_airstrike_timer_get() ? "On" : "Off"); }
static void a_airst(int d)             { (void)d; game_airstrike_timer_set(!game_airstrike_timer_get()); }
static void t_breath(char *o, size_t n) { snprintf(o, n, "%s", game_breath_get() ? "On" : "Off"); }
static void a_breath(int d)            { (void)d; game_breath_set(!game_breath_get()); }
static int  breath_is_on(void)         { return game_breath_get(); }
static void t_breathv(char *o, size_t n) { snprintf(o, n, "%d%%", game_breathvol_get()); }
static void a_breathv(int d)           { game_breathvol_set(game_breathvol_get() + 10 * d); }
static void t_sway(char *o, size_t n)  { snprintf(o, n, "%s", game_sway_get() ? "On" : "Off"); }
static void a_sway(int d)              { (void)d; game_sway_set(!game_sway_get()); }
static int  sway_is_on(void)           { return game_sway_get(); }
static void t_swayst(char *o, size_t n) { snprintf(o, n, "%d", game_swaystr_get()); }
static void a_swayst(int d)            { game_swaystr_set(game_swaystr_get() + d); }
static void t_wdirt(int k, char *o, size_t n) { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = game_weapondirt_get(k); snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_wdirt(int k, int d)             { game_weapondirt_set(k, (game_weapondirt_get(k) + d + 4) % 4); }
/* lens effects: Off / Low / Normal / High = 0 / 40 / 70 / 100 */
static void lfx_text(int k, char *o, size_t n) { if (g_light_fx[k] <= 0) snprintf(o, n, "Off"); else snprintf(o, n, "%d%%", g_light_fx[k]); }
static void lfx_act(int k, int d) { int v = g_light_fx[k] + d * 10; g_light_fx[k] = v < 0 ? 0 : v > 200 ? 200 : v; }
static void t_lflare(char *o, size_t n) { lfx_text(0, o, n); }
static void a_lflare(int d)             { lfx_act(0, d); }
static void t_lstar(char *o, size_t n)  { lfx_text(2, o, n); }
static void a_lstar(int d)              { lfx_act(2, d); }
static void t_ldazzle(char *o, size_t n) { lfx_text(4, o, n); }
static void a_ldazzle(int d)            { lfx_act(4, d); }
static void t_ldirt(char *o, size_t n)  { lfx_text(3, o, n); }
static void a_ldirt(int d)              { lfx_act(3, d); }
static void t_wlight(char *o, size_t n) { static const char *nm[] = { "Off", "Low", "Normal", "High" }; snprintf(o, n, "%s", nm[game_weaponlight_get()]); }
static void t_mosin_tone(char *o,size_t n) { snprintf(o,n,"%d%%",g_mosin_tone); }
static void a_mosin_tone(int d) { g_mosin_tone=mosin_limit(g_mosin_tone+d,10,100); }
static void t_mosin_shine(char *o,size_t n) { snprintf(o,n,"%d%%",g_mosin_shine); }
static void a_mosin_shine(int d) { g_mosin_shine=mosin_limit(g_mosin_shine+d,0,200); }
static void t_mosin_width(char *o,size_t n) { snprintf(o,n,"%d%%",g_mosin_width); }
static void a_mosin_width(int d) { g_mosin_width=mosin_limit(g_mosin_width+d,0,100); }
static void t_mosin_height(char *o,size_t n) { snprintf(o,n,"%d%%",g_mosin_height); }
static void a_mosin_height(int d) { g_mosin_height=mosin_limit(g_mosin_height+d,0,200); }
static void t_mosin_ao(char *o,size_t n) { snprintf(o,n,"%d%%",g_mosin_ao); }
static void a_mosin_ao(int d) { g_mosin_ao=mosin_limit(g_mosin_ao+d,0,150); }
static void a_wlight(int d) { game_weaponlight_set((game_weaponlight_get() + d + 4) % 4); }
static void t_wblood(char *o, size_t n) { t_wdirt(0, o, n); }
static void a_wblood(int d)             { a_wdirt(0, d); }
static void t_wdust(char *o, size_t n)  { t_wdirt(1, o, n); }
static void a_wdust(int d)              { a_wdirt(1, d); }
static void t_wlens(char *o, size_t n) { snprintf(o, n, "%s", nv2a_gpu_weapon_lens_get() ? "Water lens" : "Classic drops"); }
static void a_wlens(int d)              { (void)d; nv2a_gpu_weapon_lens_set(!nv2a_gpu_weapon_lens_get()); }
static void t_wrain(char *o, size_t n)  { t_wdirt(2, o, n); }
static void a_wrain(int d)              { a_wdirt(2, d); }static void t_gsway(char *o, size_t n) { snprintf(o, n, "%s", game_gunsway_get() ? "On" : "Off"); }
static void a_gsway(int d)             { (void)d; game_gunsway_set(!game_gunsway_get()); }
static int  gsway_is_on(void)          { return game_gunsway_get(); }
static void t_bflow(char *o, size_t n) { snprintf(o, n, "%s", game_blood_flow_get() ? "On" : "Off"); }
static void a_bflow(int d)             { (void)d; game_blood_flow_set(!game_blood_flow_get()); }
static void t_bfsize(char *o, size_t n) { static const char *nm[4] = { "Normal", "Big", "Bigger", "Huge" }; int v = game_blood_flow_size_get(); snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_bfsize(int d)            { game_blood_flow_size_set((game_blood_flow_size_get() + d + 4) % 4); }
static void t_blst(char *o, size_t n)  { static const char *nm[3] = { "Normal", "Big", "Huge" }; snprintf(o, n, "%s", nm[game_blast_stain_get() % 3]); }
static void a_blst(int d)              { game_blast_stain_set((game_blast_stain_get() + d + 3) % 3); }
static void t_bpool(char *o, size_t n) { snprintf(o, n, "%s", game_blood_pool_get() ? "On" : "Off"); }
static void a_bpool(int d)             { (void)d; game_blood_pool_set(!game_blood_pool_get()); }
static void t_cbob(char *o, size_t n)  { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = game_cambob_get(); snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_cbob(int d)              { game_cambob_set((game_cambob_get() + d + 4) % 4); }
int  hib_off_get(int axis);                 /* nv2a_pb_exec.c: his own body's place under the camera, cm (0 forward/back, 1 sideways, 2 height) */
void hib_off_set(int axis, int cm);
int  game_third_get(void);                  /* recomp_manual.c: over-the-shoulder third person */
void game_third_set(int on);
static void t_tps(char *o, size_t n)   { snprintf(o, n, "%s", game_third_get() ? "On" : "Off"); }
static void a_tps(int d)               { (void)d; game_third_set(!game_third_get()); }
int  game_third_ads_get(void);              /* aiming in third person: 0 first person, 1 over the shoulder */
void game_third_ads_set(int v);
static void t_tpads(char *o, size_t n) { snprintf(o, n, "%s", game_third_ads_get() ? "Over the shoulder" : "First person"); }
static void a_tpads(int d)             { (void)d; game_third_ads_set(!game_third_ads_get()); }
static void r_tpads(void)              { game_third_ads_set(0); }
static int  d_tpads(void)              { return game_third_ads_get() == 0; }
static int  v_fpb(void)                 { return game_fpbody_get(); }
int  game_third_cam_get(int w);             /* recomp_manual.c: the third person camera (cm / degrees, 0 = as in first person) */
void game_third_cam_set(int w, int v);
static int  v_tps(void)                 { return game_third_get(); }
static int  tpc_step(int v, int d, int st) { int q = (v + 1000 * st) / st * st - 1000 * st; return d > 0 ? q + st : q == v ? q - st : q; }   /* to the next multiple of st */
static int  tpc_fov(int w)              { int v = game_third_cam_get(w); return v ? v : (int)((w == 4 ? game_fov_get() : game_ads_fov_get()) + 0.5f); }
static void t_tpc0(char *o, size_t n) { snprintf(o, n, "%d cm", game_third_cam_get(0)); }
static void a_tpc0(int d)            { game_third_cam_set(0, tpc_step(game_third_cam_get(0), d, 10)); }
static void r_tpc0(void)             { game_third_cam_set(0, 220); }
static int  d_tpc0(void)             { return game_third_cam_get(0) == 220; }
static void t_tpc1(char *o, size_t n) { snprintf(o, n, "%d cm", game_third_cam_get(1)); }
static void a_tpc1(int d)            { game_third_cam_set(1, tpc_step(game_third_cam_get(1), d, 10)); }
static void r_tpc1(void)             { game_third_cam_set(1, 100); }
static int  d_tpc1(void)             { return game_third_cam_get(1) == 100; }
static void t_tpc2(char *o, size_t n) { snprintf(o, n, "%+d cm", game_third_cam_get(2)); }
static void a_tpc2(int d)            { game_third_cam_set(2, tpc_step(game_third_cam_get(2), d, 5)); }
static void r_tpc2(void)             { game_third_cam_set(2, 55); }
static int  d_tpc2(void)             { return game_third_cam_get(2) == 55; }
static void t_tpc3(char *o, size_t n) { snprintf(o, n, "%+d cm", game_third_cam_get(3)); }
static void a_tpc3(int d)            { game_third_cam_set(3, tpc_step(game_third_cam_get(3), d, 5)); }
static void r_tpc3(void)             { game_third_cam_set(3, 22); }
static int  d_tpc3(void)             { return game_third_cam_get(3) == 22; }
static void t_tpc4(char *o, size_t n) { snprintf(o, n, "%d\xC2\xB0", tpc_fov(4)); }
static void a_tpc4(int d)            { game_third_cam_set(4, tpc_fov(4) + 5 * d); }
static void r_tpc4(void)             { game_third_cam_set(4, 0); }
static int  d_tpc4(void)             { return game_third_cam_get(4) == 0; }
static void t_tpc5(char *o, size_t n) { snprintf(o, n, "%d\xC2\xB0", tpc_fov(5)); }
static void a_tpc5(int d)            { game_third_cam_set(5, tpc_fov(5) + 5 * d); }
static void r_tpc5(void)             { game_third_cam_set(5, 0); }
static int  d_tpc5(void)             { return game_third_cam_get(5) == 0; }
int  game_tph_get(int w);                    /* recomp_manual.c: the gun in the soldier's hand, for the weapon held now (0..2 cm, 3..5 degrees, 6 pose) */
void game_tph_set(int w, int v);
const char *game_tph_name(void);
static int  v_tph(void)                 { return game_third_get() && game_tph_name()[0]; }
static void tph_txt(char *o, size_t n, int w, const char *unit) { snprintf(o, n, "%+d%s (%s)", game_tph_get(w), unit, game_tph_name()); }
static void t_tph6(char *o, size_t n) { static const char *nm[5] = { "Auto", "Rifle", "Side magazine", "Bazooka", "Pistol" }; int v = game_tph_get(6) + 1; snprintf(o, n, "%s", nm[v < 0 || v > 4 ? 0 : v]); }
static void a_tph6(int d)             { game_tph_set(6, (game_tph_get(6) + 1 + (d < 0 ? 4 : 1)) % 5 - 1); }
static void r_tph6(void)              { game_tph_set(6, -1); }
static int  d_tph6(void)              { return game_tph_get(6) == -1; }
static void t_tph0(char *o, size_t n) { tph_txt(o, n, 0, " cm"); }
static void a_tph0(int d)             { game_tph_set(0, game_tph_get(0) + (d < 0 ? -1 : 1)); }
static void r_tph0(void)              { game_tph_set(0, 0); }
static int  d_tph0(void)              { return game_tph_get(0) == 0; }
static void t_tph1(char *o, size_t n) { tph_txt(o, n, 1, " cm"); }
static void a_tph1(int d)             { game_tph_set(1, game_tph_get(1) + (d < 0 ? -1 : 1)); }
static void r_tph1(void)              { game_tph_set(1, 0); }
static int  d_tph1(void)              { return game_tph_get(1) == 0; }
static void t_tph2(char *o, size_t n) { tph_txt(o, n, 2, " cm"); }
static void a_tph2(int d)             { game_tph_set(2, game_tph_get(2) + (d < 0 ? -1 : 1)); }
static void r_tph2(void)              { game_tph_set(2, 0); }
static int  d_tph2(void)              { return game_tph_get(2) == 0; }
static void t_tph3(char *o, size_t n) { tph_txt(o, n, 3, "\xC2\xB0"); }
static void a_tph3(int d)             { game_tph_set(3, game_tph_get(3) + (d < 0 ? -1 : 1)); }
static void r_tph3(void)              { game_tph_set(3, 0); }
static int  d_tph3(void)              { return game_tph_get(3) == 0; }
static void t_tph4(char *o, size_t n) { tph_txt(o, n, 4, "\xC2\xB0"); }
static void a_tph4(int d)             { game_tph_set(4, game_tph_get(4) + (d < 0 ? -1 : 1)); }
static void r_tph4(void)              { game_tph_set(4, 0); }
static int  d_tph4(void)              { return game_tph_get(4) == 0; }
static void t_tph5(char *o, size_t n) { tph_txt(o, n, 5, "\xC2\xB0"); }
static void a_tph5(int d)             { game_tph_set(5, game_tph_get(5) + (d < 0 ? -1 : 1)); }
static void r_tph5(void)              { game_tph_set(5, 0); }
static int  d_tph5(void)              { return game_tph_get(5) == 0; }
static void t_hbk(char *o, size_t n)   { snprintf(o, n, "%+d cm", hib_off_get(0)); }
static void a_hbk(int d)               { hib_off_set(0, hib_off_get(0) + (d < 0 ? -1 : 1)); }
static void r_hbk(void)                { hib_off_set(0, 10); }
static int  d_hbk(void)                { return hib_off_get(0) == 10; }
static void t_hsd(char *o, size_t n)   { snprintf(o, n, "%+d cm", hib_off_get(1)); }
static void a_hsd(int d)               { hib_off_set(1, hib_off_get(1) + (d < 0 ? -1 : 1)); }
static void r_hsd(void)                { hib_off_set(1, 0); }
static int  d_hsd(void)                { return hib_off_get(1) == 0; }
static void t_hup(char *o, size_t n)   { snprintf(o, n, "%+d cm", hib_off_get(2)); }
static void a_hup(int d)               { hib_off_set(2, hib_off_get(2) + (d < 0 ? -1 : 1)); }
static void r_hup(void)                { hib_off_set(2, 0); }
static int  d_hup(void)                { return hib_off_get(2) == 0; }
static void t_fpb(char *o, size_t n)   { snprintf(o, n, "%s", game_fpbody_get() ? "On" : "Off"); }
static void a_fpb(int d)               { (void)d; game_fpbody_set(!game_fpbody_get()); }
static void t_dcp(char *o, size_t n)   { snprintf(o, n, "%s", game_decap_get() ? "On" : "Off"); }
static void a_dcp(int d)               { (void)d; game_decap_set(!game_decap_get()); }
static void t_gibs(char *o, size_t n)  { snprintf(o, n, "%s", game_gibs_get() ? "On" : "Off"); }
static void a_gibs(int d)              { (void)d; game_gibs_set(!game_gibs_get()); }
static void t_alean(char *o, size_t n) { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = game_autolean_get(); snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_alean(int d)             { game_autolean_set((game_autolean_get() + d + 4) % 4); }
static void t_recoil(char *o, size_t n) { static const char *nm[4] = { "Original", "Medium", "High", "Extreme" }; int v = game_recoil_get(); snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_recoil(int d)            { game_recoil_set((game_recoil_get() + d + 4) % 4); if (game_recoil_get() > 0 && game_super_accuracy_get()) game_super_accuracy_set(0); }   /* Super Accuracy zeroes the game's kick: the two exclude each other */
static void t_mount(char *o, size_t n) { snprintf(o, n, "%s", game_mount_get() ? "On" : "Off"); }
static void a_mount(int d)             { (void)d; game_mount_set(!game_mount_get()); }
static void t_gswayst(char *o, size_t n) { snprintf(o, n, "%d", game_gunswaystr_get()); }
static void a_gswayst(int d)           { game_gunswaystr_set(game_gunswaystr_get() + d); }
static void t_fcam(char *o, size_t n)  { snprintf(o, n, "%s", game_freecam_get() ? "On" : "Off"); }
static void a_fcam(int d)              { (void)d; game_freecam_set(!game_freecam_get()); }
static void t_fcamw(char *o, size_t n) { snprintf(o, n, "%s", game_freecamworld_get() ? "Running" : "Frozen"); }
static void a_fcamw(int d)             { (void)d; game_freecamworld_set(!game_freecamworld_get()); }
static void t_fcams(char *o, size_t n) { snprintf(o, n, "%d", game_freecamspeed_get()); }
static void a_fcams(int d)             { game_freecamspeed_set(game_freecamspeed_get() + d); }
static void t_edit(char *o, size_t n)  { snprintf(o, n, "%s", game_editor_get() ? "On" : "Off"); }
static void a_edit(int d)              { (void)d; game_editor_set(!game_editor_get()); }
static void t_xhair(char *o, size_t n) { snprintf(o, n, "%s", texdec_crosshair_hide_get() ? "Hide" : "Show"); }
static void a_xhair(int d)             { (void)d; texdec_crosshair_hide_set(!texdec_crosshair_hide_get()); }
static void t_fpsc(char *o, size_t n) { snprintf(o, n, "%s", g_show_fps ? "On" : "Off"); }
static void a_fpsc(int d)             { (void)d; g_show_fps = !g_show_fps; }
static void t_sens(char *o, size_t n) { snprintf(o, n, "%.1f", mkb_get_sens()); }
static void a_sens(int d)
{
    double v = mkb_get_sens() + 0.1 * d;
    mkb_set_sens(v < 0.1 ? 0.1 : v > 5.0 ? 5.0 : (double)(int)(v * 10.0 + 0.5) / 10.0);
}
static void t_autoaim(char *o, size_t n) { snprintf(o,n,"%s",g_auto_aim ? "On" : "Off"); }
static void a_autoaim(int d) { (void)d; InterlockedExchange(&g_auto_aim,!g_auto_aim); }
static void t_inv(char *o, size_t n)  { snprintf(o, n, "%s", mkb_get_invert_y() ? "On" : "Off"); }
static void a_inv(int d)              { (void)d; mkb_set_invert_y(!mkb_get_invert_y()); }
static void t_fps(char *o, size_t n)  { snprintf(o, n, "%d", s_fps_list[s_fps]); }
static void a_fps(int d)              { s_fps = (s_fps + d + s_fps_n) % s_fps_n; }
static int  p_fps(void)               { return s_fps != s_fps_run; }
static void t_res(char *o, size_t n)  { snprintf(o, n, "%s", s_res_list[s_res]); }
static void a_res(int d)              { s_res = (s_res + d + s_res_n) % s_res_n; }
static int  p_res(void)               { return s_res != s_res_run; }
static void t_asp(char *o, size_t n)  { snprintf(o, n, "%s", k_asp_names[s_asp]); }
static void a_asp(int d)
{
    extern void recomp_wide_select(int mode);
    s_asp = (s_asp + d + 5) % 5;
    if (s_asp_run && s_asp)
        recomp_wide_select(s_asp == s_asp_run ? 0 : s_asp);
}
static int  p_asp(void)
{
    return (!s_asp) != (!s_asp_run);
}
static void t_full(char *o, size_t n) { snprintf(o, n, "%s", s_full ? "On" : "Off"); }
static void a_full(int d)             { (void)d; s_full = !s_full; }
static int  p_full(void)              { return s_full != s_full_run; }
static void t_split(char *o, size_t n) { snprintf(o, n, "%s", s_split ? "On" : "Off"); }
static void a_split(int d)            { (void)d; s_split = !s_split; }
static void t_campaign_coop(char *o,size_t n) { snprintf(o,n,"%s",s_campaign_coop?"On":"Off"); }
static void a_campaign_coop(int d) { (void)d; s_campaign_coop=!s_campaign_coop; }
static int p_campaign_coop(void) { return s_campaign_coop!=s_campaign_coop_run; }
static void coop_angle_text(char *o, size_t n, int p) {
    if (rs_coop_fov[p]) snprintf(o,n,"%d\xC2\xB0",rs_coop_fov[p]);
    else snprintf(o,n,"Default");
}
static void coop_angle_step(int p, int d) {
    int v = rs_coop_fov[p];
    rs_coop_fov[p] = !v ? (d > 0 ? 60 : 120) : v == 120 && d > 0 ? 0 : coop_angle_limit(v+5*d);
}
static void t_coop1(char *o,size_t n) { coop_angle_text(o,n,0); }
static void t_coop2(char *o,size_t n) { coop_angle_text(o,n,1); }
static void a_coop1(int d) { coop_angle_step(0,d); }
static void a_coop2(int d) { coop_angle_step(1,d); }
static void t_coopnames(char *o,size_t n) { snprintf(o,n,"%s",g_coop_names?"On":"Off"); }
static void a_coopnames(int d) { (void)d; g_coop_names = !g_coop_names; }
static int  p_split(void)             { return s_split != s_split_run; }static void t_sdump(char *o, size_t n){ snprintf(o, n, "%s", s_sdump ? "On" : "Off"); }
static void a_sdump(int d)            { (void)d; s_sdump = !s_sdump; }
static int  p_sdump(void)             { return s_sdump != s_sdump_run; }
static void t_tdump(char *o, size_t n){ snprintf(o, n, "%s", s_tdump == 2 ? "DDS" : s_tdump ? "PNG" : "Off"); }
static void a_tdump(int d)            { s_tdump = (s_tdump + d + 3) % 3; }
/* Extract all textures: icon_swap.c reads every mission's own files and writes all their textures (one folder per mission, plus the shared art) */
extern int icon_swap_dump_all(int as_dds);
extern int icon_swap_dump_all_status(int *done, int *total, int *written);
static void t_xall(char *o, size_t n)
{
    int d = 0, t = 0, w = 0, st = icon_swap_dump_all_status(&d, &t, &w);
    if (st == 1)      snprintf(o, n, "Working %d / %d", d, t);
    else if (st == 2) snprintf(o, n, "Done, %d new files", w);
    else              snprintf(o, n, "Press A / Enter");
}
static void a_xall(int d)             { (void)d; icon_swap_dump_all(s_tdump == 2); }
static void t_tmod(char *o, size_t n) { snprintf(o, n, "%s", texdec_texmod_get() ? "On" : "Off"); }
static void a_tmod(int d)             { (void)d; texdec_texmod_set(!texdec_texmod_get()); }
static int  p_tdump(void)             { return s_tdump != s_tdump_run; }
static void t_lang(char *o, size_t n) { snprintf(o, n, "%s", s_lang_list[s_lang]); if (o[0] >= 'a' && o[0] <= 'z') o[0] -= 32; }
static void a_lang(int d)             { s_lang = (s_lang + d + s_lang_n) % s_lang_n; }
static int  p_lang(void)              { return s_lang != s_lang_run; }
static int  p_any(void)               { return p_asp() || p_fps() || p_res() || p_full() || p_split() || p_campaign_coop() || p_tdump() || p_sdump() || p_lang(); }
static void t_apply(char *o, size_t n){ snprintf(o, n, "%s", p_any() ? "Press A / Enter" : "Nothing to apply"); }
static void a_apply(int d);

static void t_ctl(char *o, size_t n)  { snprintf(o, n, "Open..."); }
static void a_ctl(int d)              { (void)d; s_page = 1; s_csel = 0; s_ctop = 0; s_ccol = 0; }
static void t_fog(char *o, size_t n)  { snprintf(o, n, "x%.1f", nv2a_fog_mult_get()); }
static void a_fog(int d)              { nv2a_fog_mult_set(nv2a_fog_mult_get() + 0.5f * (float)d); }
static void t_aniso(char *o, size_t n){ if (g_gpu_aniso > 1) snprintf(o, n, "%dx", g_gpu_aniso); else snprintf(o, n, "Off"); }
static void a_aniso(int d)
{
    static const int lv[] = { 1, 2, 4, 8, 16 };
    int i, cur = 0;
    for (i = 0; i < 5; i++)
        if (lv[i] == g_gpu_aniso)
            cur = i;
    g_gpu_aniso = lv[(cur + d + 5) % 5];
}
static void t_plx(char *o, size_t n)  { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = g_gpu_parallax; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_plx(int d)              { g_gpu_parallax = (g_gpu_parallax + d + 4) % 4; }
static void t_ao(char *o, size_t n)   { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = g_gpu_ao; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_ao(int d)               { g_gpu_ao = (g_gpu_ao + d + 4) % 4; }
static void t_cs(char *o, size_t n)   { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = g_gpu_cs; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_cs(int d)               { g_gpu_cs = (g_gpu_cs + d + 4) % 4; }
static void t_xl(char *o, size_t n)   { static const char *nm[4] = { "Off", "Low", "Normal", "High" }; int v = g_gpu_xl; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_xl(int d)               { g_gpu_xl = (g_gpu_xl + d + 4) % 4; }
static void t_sh(char *o, size_t n)   { static const char *nm[4] = { "Off", "Low", "Medium", "High" }; int v = g_gpu_spec; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_sh(int d)               { g_gpu_spec = (g_gpu_spec + d + 4) % 4; }
static void t_sky(char *o, size_t n)  { snprintf(o, n, "%s", g_gpu_sky > 0 ? "On" : "Off"); }
static void a_sky(int d)              { (void)d; g_gpu_sky = g_gpu_sky > 0 ? 0 : 1; }
static void t_spl(char *o, size_t n)  { static const char *nm[4] = { "Off", "Few", "Normal", "Many" }; int v = g_gpu_planes; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 3 ? 3 : v]); }
static void a_spl(int d)              { g_gpu_planes = (g_gpu_planes + d + 4) % 4; }
static void t_splv(char *o, size_t n) { snprintf(o, n, "%d%%", g_planes_vol); }
static void a_splv(int d)             { int v = g_planes_vol + d * 10; g_planes_vol = v < 0 ? 0 : v > 150 ? 150 : v; }
static void t_spre(char *o, size_t n)
{
    snprintf(o, n, "%s", nv2a_gpu_shader_preload_get() ? "On" : "Off");
}
static void a_spre(int d)             { (void)d; nv2a_gpu_shader_preload_set(!nv2a_gpu_shader_preload_get()); }
static void t_mblur(char *o, size_t n) { static const char *nm[5] = { "Off", "Low", "Medium", "High", "Extreme" }; int v = g_gpu_mb; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 4 ? 4 : v]); }
static void a_mblur(int d)            { g_gpu_mb = (g_gpu_mb + d + 5) % 5; }
static void t_sfm(char *o, size_t n)  { snprintf(o, n, "%s", sf_mode_name(g_gpu_filter)); }
static void a_sfm(int d)              { int c = sf_mode_count(); g_gpu_filter = (g_gpu_filter + d + c) % c; }
static void t_sfs(char *o, size_t n)  { static const char *nm[3] = { "Low", "Medium", "High" }; int v = g_gpu_filter_str; snprintf(o, n, "%s", nm[v < 0 ? 0 : v > 2 ? 2 : v]); }
static void a_sfs(int d)              { g_gpu_filter_str = (g_gpu_filter_str + d + 3) % 3; }
static int  v_lens(void)              { return recomp_screenfx_rain_style_get(); }
static int  v_sfs(void)               { return g_gpu_filter > 0; }       /* the strength row (and the preview) are only there while a filter is chosen */
static void t_fxaa(char *o, size_t n) { snprintf(o, n, "%s", g_gpu_fxaa ? "On" : "Off"); }
static void a_fxaa(int d)             { (void)d; g_gpu_fxaa = !g_gpu_fxaa; }
/* the picture grade: every value 0..100, 50 = the game's own, steps of 5 */
static int rs_step5(int v, int d) { v += 5 * d; return v < 0 ? 0 : v > 100 ? 100 : v; }
static void t_gam(char *o, size_t n)  { snprintf(o, n, "%d", g_gpu_gamma); }
static void a_gam(int d)              { g_gpu_gamma = rs_step5(g_gpu_gamma, d); }
static void r_gam(void)               { g_gpu_gamma = 50; }
static int  d_gam(void)               { return g_gpu_gamma == 50; }
static void t_con(char *o, size_t n)  { snprintf(o, n, "%d", g_gpu_contrast); }
static void a_con(int d)              { g_gpu_contrast = rs_step5(g_gpu_contrast, d); }
static void r_con(void)               { g_gpu_contrast = 50; }
static int  d_con(void)               { return g_gpu_contrast == 50; }
static void t_bri(char *o, size_t n)  { snprintf(o, n, "%d", g_gpu_brightness); }
static void a_bri(int d)              { g_gpu_brightness = rs_step5(g_gpu_brightness, d); }
static void r_bri(void)               { g_gpu_brightness = 50; }
static int  d_bri(void)               { return g_gpu_brightness == 50; }
static void t_sat(char *o, size_t n)  { snprintf(o, n, "%d", g_gpu_saturation); }
static void a_sat(int d)              { g_gpu_saturation = rs_step5(g_gpu_saturation, d); }
static void r_sat(void)               { g_gpu_saturation = 50; }
static int  d_sat(void)               { return g_gpu_saturation == 50; }
static void t_spd(char *o, size_t n)  { snprintf(o, n, "x%.1f", mkb_get_sprint_speed()); }
static void a_spd(int d)              { mkb_set_sprint_speed((float)(int)((mkb_get_sprint_speed() + 0.1f * (float)d) * 10.0f + 0.5f) / 10.0f); }
static void t_stam(char *o, size_t n) { snprintf(o, n, "%.0f s", mkb_get_sprint_time()); }
static void a_stam(int d)             { mkb_set_sprint_time(mkb_get_sprint_time() + (float)d); }
static void t_rec(char *o, size_t n)  { snprintf(o, n, "%.0f s", mkb_get_sprint_recover()); }
static void a_rec(int d)              { mkb_set_sprint_recover(mkb_get_sprint_recover() + (float)d); }

static void t_cut(char *o, size_t n)
{
    int m = game_cutscene_mode_get();
    snprintf(o, n, "%s", m == 2 ? "Never show" : m == 1 ? "Play, game's own skip" : "Play, button skips");
}
static void a_cut(int d)              { game_cutscene_mode_set((game_cutscene_mode_get() + d + 3) % 3); }

static void t_icm(char *o, size_t n)
{
    snprintf(o, n, "%s", mkb_get_icon_mode() == 1 ? "Gamepad" : mkb_get_icon_mode() == 2 ? "Keyboard" : "Auto (last used)");
}
static void a_icm(int d)              { mkb_set_icon_mode((mkb_get_icon_mode() + d + 3) % 3); }
static const char *const k_icon_style_name[5] = { "Xbox", "Xbox 360", "PS2 / PS3", "PS4", "PS5" };
static void t_ics(char *o, size_t n)  { snprintf(o, n, "%s", k_icon_style_name[mkb_get_icon_style() % 5]); }
static void a_ics(int d)              { mkb_set_icon_style((mkb_get_icon_style() + (d < 0 ? 4 : 1)) % 5); }

static void t_mlang(char *o, size_t n);
static void a_mlang(int d);
static void t_sui(char *o, size_t n)  { snprintf(o, n, "%s", s_slider_ui ? "Sliders" : "Arrows"); }
static void a_sui(int d)              { (void)d; s_slider_ui = !s_slider_ui; }

static void t_sqm(char *o, size_t n)  { snprintf(o, n, "%s", g_sqm_on ? "On" : "Off"); }
static void a_sqm(int d)              { (void)d; g_sqm_on = !g_sqm_on; }
static int  v_sqm(void)               { return g_sqm_on; }          /* the look rows (and the preview) only while the marker is on */
static void t_sqs(char *o, size_t n)  { static const char *nm[4] = { "Original", "Down arrow", "Triangle", "Double arrow" }; snprintf(o, n, "%s", nm[g_sqm_shape & 3]); }
static void a_sqs(int d)              { g_sqm_shape = (g_sqm_shape + d + 4) % 4; texdec_sqm_changed(); }
static void t_sqz(char *o, size_t n)  { snprintf(o, n, "%d%%", g_sqm_size); }
static void a_sqz(int d)              { int v = g_sqm_size + d * 10; g_sqm_size = v < 50 ? 50 : v > 150 ? 150 : v; }
static void t_sqo(char *o, size_t n)  { snprintf(o, n, "%d%%", g_sqm_op); }
static void a_sqo(int d)              { int v = g_sqm_op + d * 10; g_sqm_op = v < 20 ? 20 : v > 100 ? 100 : v; }
static void t_sqc(char *o, size_t n)  { static const char *nm[5] = { "Green", "White", "Blue", "Yellow", "Cyan" }; snprintf(o, n, "%s", nm[g_sqm_col < 0 || g_sqm_col > 4 ? 0 : g_sqm_col]); }
static void a_sqc(int d)              { g_sqm_col = (g_sqm_col + d + 5) % 5; }

static const RsRow k_rows[] = {
    { "Pickup glow", "Ground items pulse softly. Turn off to restore the original floating icons.", t_pickup_glint, a_pickup_glint, NULL },
    { "Menu language",       "live",             t_mlang, a_mlang, NULL },
    { "Value style",         "live; Sliders = a slider beside each row that has several values (drag it with the mouse). Arrows = the old rows you step with Left / Right", t_sui, a_sui, NULL },
    { "FOV",                 "live",             t_fov,  a_fov,  NULL   },
    { "FOV (ADS)",           "live",             t_adsfov, a_adsfov, NULL },
    { "Draw distance",       "live; how far objects and level pieces are drawn. A higher value costs a few frames", t_draw, a_draw, NULL   },
    { "Automatic fire speed", "live; how fast automatic guns (MP40, Thompson...) may fire. Fast = the game's own speed, which is quicker than intended above 30 fps", t_fire, a_fire, NULL },
    { "Model detail",        "live; Higher and Highest draw more polygons at a distance, so they can cost frames", t_lod, a_lod, NULL },
    { "Fog distance",        "live",             t_fog,  a_fog,  NULL   },
    { "Anisotropic filtering", "live",           t_aniso, a_aniso, NULL },
    { "FXAA anti-aliasing",  "live",             t_fxaa, a_fxaa, NULL   },
    { "Gamma",               "live",             t_gam, a_gam, NULL, NULL, NULL, NULL, NULL, NULL, r_gam, d_gam },
    { "Contrast",            "live",             t_con, a_con, NULL, NULL, NULL, NULL, NULL, NULL, r_con, d_con },
    { "Brightness",          "live",             t_bri, a_bri, NULL, NULL, NULL, NULL, NULL, NULL, r_bri, d_bri },
    { "Saturation",          "live",             t_sat, a_sat, NULL, NULL, NULL, NULL, NULL, NULL, r_sat, d_sat },
    { "Ambient occlusion",  "live; soft contact shadows where surfaces meet (corners, under crates, behind props), made from the game's own depth. Runs on the world only, not the weapon or the HUD. Low / Medium / High = more samples and a wider reach, each costs frames. Smoke and effects drawn before the weapon get a little shade too", t_ao, a_ao, NULL },
    { "Contact shadows",     "live; short shadows cast from props, walls, bodies and ledges onto the ground and surfaces next to them, in the direction the scene's light comes from (found from the picture). Made from the game's own depth, world only, not the weapon or the HUD. Low / Medium / High = longer and more precise shadows", t_cs, a_cs, NULL },
    { "Specular surfaces",       "live; Sunlight glints on world surfaces. Higher levels make highlights brighter and sharper.", t_sh, a_sh, NULL },
    { "Motion blur",         "live; smears the world along the way the camera moved (turning and walking), like a camera shutter. Made from the game's own depth and the camera of the last frame, so it follows the real movement; the weapon and the HUD stay sharp and moving enemies are not smeared on their own. Low / Medium / High = a longer smear, Extreme = a very long one. One extra full-screen pass", t_mblur, a_mblur, NULL },
    { "Lens flare",          "live; the sun throws coloured ghost circles and a pale rainbow ring that move as the camera turns; lamps throw small reflections. The sun works on its own; lamps and fires also need Weapon Lighting on", t_lflare, a_lflare, NULL },
    { "Starburst",           "live; sharp rays from strong lights: eight for the sun, turning as it crosses the screen, a small four-ray cross for lamps; stronger the more directly you look at the light. Fire has none. The sun works on its own; lamps also need Weapon Lighting on", t_lstar, a_lstar, NULL },
    { "Light dazzle",        "live; looking straight at the sun or a strong lamp (it has to be at or right next to the crosshair) lowers the brightness of the world at once, and the longer you keep looking the darker it gets. Look away and it clears slowly, leaving grey, washed colours, a slight blur and a dark spot for a moment. 0 = off, 100% = normal, up to 200%", t_ldazzle, a_ldazzle, NULL },
    { "Lens dirt",           "live; floating dust discs and dots that light up when you look near strong light (the sun, lamps, a bright sky). The number is how MANY there are, not how strong. 0 = off, 100% = normal, up to 200%. Works without Weapon Lighting. A full-screen pass runs while it is on", t_ldirt, a_ldirt, NULL },
    { "Screen filter",       "live; a film look over the world and the gun (the HUD stays clean): 35mm / 16mm film grain, 1940 newsreel (black and white, dust, flicker), bleach bypass, desaturated steel blue, vignette, chromatic aberration. One at a time. Pick one and a preview picture appears below, changing as you move through the choices. One extra full-screen pass while it is on", t_sfm, a_sfm, NULL },
    { "Filter strength",     "live; how strong the chosen filter is. Only listed while a filter is on", t_sfs, a_sfs, NULL, NULL, NULL, NULL, NULL, v_sfs },
    { "Sky",                 "Daytime sun behind clouds and aircraft, drifting clouds, moon and stars. Also controls sunlight on the weapon when Weapon Lighting is enabled.", t_sky, a_sky, NULL },
    { "Sky planes",          "live; fighters that cross the sky, a slow high formation of bombers or transports, anti-aircraft bursts and tracer streaks climbing from the ground, now and then a plane that goes down burning, all with their sounds. Scenery only: nothing can be hit and nothing hits you. Few / Normal / Many = how often. St. Nazaire is rain and night, so there you only hear them and see the flak. Pictures in mods\\recomp\\planes, sounds in mods\\recomp\\sounds\\planes. Costs nothing while no plane is on screen", t_spl, a_spl, NULL },
    { "Plane sounds",        "live; the loudness of the planes, explosions and anti-aircraft in the sky. They are kept apart from the game's own sound, so the Echo setting does not touch them", t_splv, a_splv, NULL },
    { "Shader preload",      "Makes every shader in shader_cache ready while the logos and menus play, so a new place does not slow down or pop in. Applies at the next start; turning it On now starts the work at once. Off = shaders are made when first seen (the old behaviour). Which shaders are known is saved in shader_cache\\setups.bin as you play", t_spre, a_spre, NULL },
    { "Parallax",            "live; walls, floors and ground get real depth when seen at an angle (stones, bricks, cracks). Low = one shifted sample, Medium and High search through layers and cost more frames. First visit of a place compiles a shader, so the first moments can stutter", t_plx, a_plx, NULL },
    { "Super Accuracy",      "applies in a mission", t_acc, a_acc, NULL },
    { "Enemy count (heavy)", "applies at the next mission load; x2 to x5 times the enemies that spawn points create (max x5), on every difficulty. Heavy: costs frames, keep it low on a slower PC", t_ecnt, a_ecnt, NULL },
    { "HUD: Compass", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh0, a_hh0, NULL },
    { "HUD: Health ring", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh1, a_hh1, NULL },
    { "HUD: Medkit count", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh2, a_hh2, NULL },
    { "HUD: Revive icon", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh3, a_hh3, NULL },
    { "HUD: Stance icon", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh4, a_hh4, NULL },
    { "HUD: Ammo", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh5, a_hh5, NULL },
    { "HUD: Grenades", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh6, a_hh6, NULL },
    { "HUD: Adrenaline bar", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh7, a_hh7, NULL },
    { "HUD: Overheat meter", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh8, a_hh8, NULL },
    { "HUD: Stopwatch", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh9, a_hh9, NULL },
    { "HUD: Demolition charge", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh10, a_hh10, NULL },
    { "HUD: Damage direction", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh11, a_hh11, NULL },
    { "HUD: Hint text", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh12, a_hh12, NULL },
    { "HUD: Out of ammo text", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh13, a_hh13, NULL },
    { "HUD: Squad commands", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh14, a_hh14, NULL },
    { "HUD: Nemesis card", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh15, a_hh15, NULL },
    { "HUD: Mission timer text", "applies at the next mission load (restart the game if nothing changes); Hide moves this part of the HUD off the screen", t_hh16, a_hh16, NULL },
    { "HUD: Compass markers", "live; hides the orange / blue / green arrows (objectives and squad mates) that the compass draws", t_hh17, a_hh17, NULL },
    { "Squad mates",         "live; Normal = the game's own. Tough: squad mates hit 3 times harder. Weak: they hit less than half as hard and miss more (wider aim error)", t_frnd, a_frnd, NULL },
    { "Damage mode",         "Normal: the game's own damage, and a Damage line in mods\\weapons works. Low damage: 7 hits (head 3); heavy guns 1 head / 2 body; the mods\\weapons Damage line is IGNORED. Live", t_dmg, a_dmg, NULL },
    { "Hit marker style",    "live; Original = the drawn X, or a picture from mods\\recomp\\screenfx\\hitmark (Airborne: grey = hit, red = kill)", t_hmst, a_hmst, NULL, NULL, NULL, NULL, game_hmstyle_draw },
    { "Hit marker opacity",  "live; how solid the hit marker is (100% = full)", t_hmop, a_hmop, NULL },
    { "Crosshair system",    "live; Original = the game's own crosshair. Game = the game's own crosshair in another shape (still spreads and turns red over an enemy). Free = our own crosshair (many shapes and colours, follows the gun while you lean). More rows appear below", t_xhsy, a_xhsy, NULL },
    { "Crosshair style",     "live; the shape (Free: pictures from mods\\recomp\\screenfx\\crosshair)", t_xhst, a_xhst, NULL, NULL, NULL, NULL, game_xhstyle_draw, v_xh },
    { "Crosshair size",      "live; size of the free crosshair", t_xhsz, a_xhsz, NULL, NULL, NULL, NULL, NULL, v_xhfree },
    { "Crosshair opacity",   "live; how solid the crosshair is (100% = full)", t_xhop, a_xhop, NULL, NULL, NULL, NULL, NULL, v_xh },
    { "Crosshair colour",    "live; colour of the free crosshair's lines", t_xhlc, a_xhlc, NULL, NULL, NULL, NULL, NULL, v_xhfree },
    { "Crosshair dot",       "live; a small round dot in the middle of the crosshair", t_xhdt, a_xhdt, NULL, NULL, NULL, NULL, NULL, v_xh },
    { "Crosshair dot colour", "live; colour of the centre dot (free crosshair)", t_xhdc, a_xhdc, NULL, NULL, NULL, NULL, NULL, v_xhfree },
    { "Mouse cursor",        "live; the pointer in the menus: Original or a picture from mods\\recomp\\cursors", t_mcur, a_mcur, NULL, NULL, NULL, NULL, game_cursorstyle_draw },
    { "Hit marker",          "live; a white X at the centre when you hit an enemy, a red X when you kill him", t_hmark, a_hmark, NULL },
    { "Friendly fire",       "live; On: your bullets hurt and can kill squad mates, and their bullets hurt you. Off: the game's own (bullets pass through)", t_ffire, a_ffire, NULL },
    { "Enemy grenades", "live; enemies that are shooting at you throw grenades, each soldier on his own: a new throw about every 10 s on Low, 5 s on Medium, 2.5 s on High (at most 2 / 3 / 5 grenades in the air at once). No throw animation, the grenade appears at the soldier's hand", t_egren, a_egren, NULL },
    { "Enemy grenade icon", "live; a warning triangle for every enemy grenade in the air (5 grenades = 5 icons) on a ring round the screen centre, in the direction of the grenade; yellow turning red as the fuse runs down. Works only while Enemy grenades is on", t_egwarn, a_egwarn, NULL },
    { "Auto switch weapon",  "live; Empty magazine = the other weapon comes up when the magazine runs empty, instead of the reload. Out of ammo = only when the weapon has no rounds left at all (magazine and reserve)", t_autosw, a_autosw, NULL },
    { "HRTF",                "live; Off = normal stereo. Low, Medium and High place each sound round your head so you can tell front from back (headphones only)", t_hps, a_hps, NULL },
    { "Echo",                "live; room reverb on every sound (shots, voices, grenades). Indoors the sound rings: small rooms a short echo, halls and tunnels a long one; in the open there is almost none. Uses the game's own collision to measure the walls and ceiling round you. Off costs nothing", t_echo, a_echo, NULL },
    { "Echo: dialogue",      "live; how much echo the speech gets (100% = the plain Echo level, up to 300%). Speech is taken to be the centre channel of the game's music-and-voice stream", t_edia, a_edia, NULL, echo_is_on, "turn Echo on first" },
    { "Echo: music",         "live; how much echo the music gets. 0% = none (default)", t_emus, a_emus, NULL, echo_is_on, "turn Echo on first" },
    { "Echo: effects",       "live; how much echo shots, steps, grenades and the other sound effects get", t_efx, a_efx, NULL, echo_is_on, "turn Echo on first" },
    { "Bullet whiz",         "live; an enemy bullet that passes close to your head without hitting makes the sound of films: a sharp crack and a zip that falls in pitch, from the side it went by on. Far shots are heard a moment later. Low / Medium / High = how loud. Your own WAV files in the mods folder, sounds, whiz replace the built-in sound", t_whiz, a_whiz, NULL },
    { "Holt voice",          "live; Holt shouts when you order the squad forward or back, with the echo of the place you stand in", t_holt, a_holt, NULL },
    { "Holt voice volume",   "live; how loud Holt's orders are", t_holtv, a_holtv, NULL, holt_is_on, "turn Holt voice on first" },
    { "Pain sounds",         "live; a pain sound when a soldier or you are hit, a scream when a soldier dies. Needs your WAV files in the mods folder, sounds, pain (see README there)", t_pain, a_pain, NULL },
    { "Pain volume",         "live; how loud the pain sounds are", t_painv, a_painv, NULL, pain_is_on, "turn Pain sounds on first" },
    { "Breathing sound",     "live; the player breathes after a moment of sprinting and while worn out. Uses the WAV files in the mods folder, sounds, breath", t_breath, a_breath, NULL },
    { "Breathing volume",    "live; how loud the breathing is", t_breathv, a_breathv, NULL, breath_is_on, "turn Breathing sound on first" },
    { "Scope sway",          "live; in a scope the aim moves in a slow wave while your health is low (red)", t_sway, a_sway, NULL },
    { "Scope sway strength", "live; 1 = faint, 5 = strong", t_swayst, a_swayst, NULL, sway_is_on, "turn Scope sway on first" },
    { "Weapon Lighting",     "live; Nearby lights reflect on the weapon. Low, Normal and High allow up to 3, 9 and 15 lights at once. Independent of Specular surfaces.", t_wlight, a_wlight, NULL },
    { "Weapon blood",        "live; blood on the weapon and hands after you are hit or enemies die close to you", t_wblood, a_wblood, NULL },
    { "Weapon dust",         "live; dust on the weapon and hands after explosions near you", t_wdust, a_wdust, NULL },
    { "Weapon rain style",   "Water lens = the same real drops as on the screen (bend the picture, slide, merge) on the weapon and hands; Classic = the old painted beads", t_wlens, a_wlens, NULL, wrain_is_on, "turn Weapon rain on first" },
    { "Weapon rain",         "live; rain drops on the weapon and hands while it rains", t_wrain, a_wrain, NULL },    { "Gun sway",            "live; the weapon has weight: it lags behind when you turn the camera and catches up with a small swing", t_gsway, a_gsway, NULL },
    { "Gun sway strength",   "live; 1 = light and quick, 5 = heavy and slow", t_gswayst, a_gswayst, NULL, gsway_is_on, "turn Gun sway on first" },
    { "Auto lean",           "live; near a wall corner the view, the gun and the body lean round it by themselves, like modern Call of Duty; Low 5, Medium 8, High 11 degrees", t_alean, a_alean, NULL },
    { "Weapon recoil",       "live; every bullet pushes the aim up and to a side and it only comes back slowly, you pull it down yourself (Original = the game's own recoil); the size depends on the gun (pistol < SMG < rifle / MG42 < shotgun); Super Accuracy turns it off; snipers keep their own kick", t_recoil, a_recoil, NULL },
    { "Weapon mounting",     "live; aim (right mouse button) and stand still beside a crate, low wall or window sill and the gun rests on it: the recoil drops to 30% and the gun sway almost stops (prone aiming rests on the ground, a bit less); a small MOUNTED badge shows", t_mount, a_mount, NULL },
    { "Blood pools",         "live; a dead soldier's blood spreads into a pool under him (it fills slowly, runs round obstacles and downhill, and ends as a flat ragged pool), then dries into a thin reddish film that shows the floor through it. The blood that spurts from a severed head or limb leaves marks where it lands. Off = the old flat decal pool", t_bpool, a_bpool, NULL },
    { "Blood flow",          "live; blood on walls splashes like real clips and runs down in drips (experimental: it may show over some game icons). Off = the old wall splat", t_bflow, a_bflow, NULL },
    { "Wall blood size",     "live; how big the blood stains on walls are: Normal = as the game gives, Big x1.4, Bigger x1.8, Huge about 1.7 m across. Applies to the next hit", t_bfsize, a_bfsize, NULL },
    { "Blast blood stain",  "live; the stain on the floor where a body is blown apart: Normal = pools and splats only, Big adds a star of blood 3.6 m across, Huge 5.5 m. Needs Blood stains", t_blst, a_blst, NULL },
    { "Camera shake",        "live; the view shakes with your steps: a soft sway when walking, a stronger and faster shake when sprinting; nothing when standing", t_cbob, a_cbob, NULL },
    { "Dismemberment",       "live; a head shot that kills an enemy blows his head off: the head disappears in a burst of blood. Also works on a body that is shot in the head after death. The game learns which part of the model is the head while soldiers are on screen, so for the first seconds of a level a head may stay whole", t_dcp, a_dcp, NULL },
    { "Gibs",                "live; needs Dismemberment. A grenade, shell, barrel or bomb that kills an enemy right beside it blows his whole body apart: meat, bone, scraps of uniform and his helmet fly, bounce and stay where they land. Farther from the blast he only loses a limb or two", t_gibs, a_gibs, NULL },
    { "Player body",        "live; look down and you see your own chest and legs (first-person body). The body is copied from a squad mate the first time one stands still in view, so it appears after you have seen one; with no squad mates in the level (or none usable) any soldier is used after a few seconds. Static idle pose, hidden when crouched or prone. Costs one extra body draw per frame", t_fpb, a_fpb, NULL },
    { "Third person",        "live; the camera over your right shoulder, closer while you aim; a scope goes back to first person. F7 in game toggles it. Your own body is shown when Player body is On. The camera comes in when a wall is behind you.", t_tps, a_tps, NULL },
    { "Third person aiming", "live; what the camera does when you aim in third person. First person = it goes to your eyes while Aim is held. Over the shoulder = it stays behind you, closer, and what you hit is what is under the crosshair. A scope always opens in first person. F8 in game switches", t_tpads, a_tpads, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpads, d_tpads },
    { "Third person distance", "live; how far the camera stays behind you. It still comes in by itself when a wall is behind you", t_tpc0, a_tpc0, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpc0, d_tpc0 },
    { "Third person distance (ADS)", "live; how far the camera stays behind you while you aim", t_tpc1, a_tpc1, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpc1, d_tpc1 },
    { "Third person sideways", "live; + = the camera over your right shoulder, 0 = straight behind you, - = over your left shoulder", t_tpc2, a_tpc2, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpc2, d_tpc2 },
    { "Third person height", "live; the camera higher (+) or lower (-) than your eyes", t_tpc3, a_tpc3, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpc3, d_tpc3 },
    { "Third person FOV", "live; the field of view in third person only. Until you change it, it is the same as FOV. Wider may cost frames", t_tpc4, a_tpc4, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpc4, d_tpc4 },
    { "Third person FOV (ADS)", "live; the field of view while aiming in third person only. Until you change it, it is the same as FOV (ADS)", t_tpc5, a_tpc5, NULL, NULL, NULL, NULL, NULL, v_tps, r_tpc5, d_tpc5 },
    { "Gun hold: pose", "live; only for the weapon you hold now, and kept for it. How the soldier holds it: Auto = chosen by the weapon, Rifle = two hands, Side magazine = as the Sten, Bazooka = on the shoulder, Pistol = one hand. Look from behind in third person while you change it. Saved in mods\\recomp\\fpbody\\gun_hold.txt", t_tph6, a_tph6, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph6, d_tph6 },
    { "Gun hold: sideways", "live; only for the weapon you hold now, and kept for it. Moves the gun in the soldier's hands: + = to its right, - = to its left", t_tph0, a_tph0, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph0, d_tph0 },
    { "Gun hold: forward", "live; only for the weapon you hold now, and kept for it. Moves the gun in the soldier's hands: + = towards the muzzle, - = back towards the shoulder", t_tph1, a_tph1, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph1, d_tph1 },
    { "Gun hold: height", "live; only for the weapon you hold now, and kept for it. Moves the gun in the soldier's hands: + = up, - = down", t_tph2, a_tph2, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph2, d_tph2 },
    { "Gun hold: turn", "live; only for the weapon you hold now, and kept for it. Turns the gun in the soldier's hands: + = the muzzle to the right, - = to the left", t_tph3, a_tph3, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph3, d_tph3 },
    { "Gun hold: muzzle up", "live; only for the weapon you hold now, and kept for it. Turns the gun in the soldier's hands: + = the muzzle up, - = the muzzle down", t_tph4, a_tph4, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph4, d_tph4 },
    { "Gun hold: roll", "live; only for the weapon you hold now, and kept for it. Rolls the gun about its barrel: + = clockwise as you see it from behind", t_tph5, a_tph5, NULL, NULL, NULL, NULL, NULL, v_tph, r_tph5, d_tph5 },
    { "Body back",           "live; your own body under the camera: more = the body further back (behind your view), less = further forward. Keypad 9 / 7 in game do the same", t_hbk, a_hbk, NULL, NULL, NULL, NULL, NULL, v_fpb, r_hbk, d_hbk },
    { "Body sideways",       "live; your own body under the camera: + = to the right, - = to the left. Keypad 3 / 1 in game do the same", t_hsd, a_hsd, NULL, NULL, NULL, NULL, NULL, v_fpb, r_hsd, d_hsd },
    { "Body height",         "live; your own body under the camera: + = higher, - = lower. Keypad + / - in game do the same", t_hup, a_hup, NULL, NULL, NULL, NULL, NULL, v_fpb, r_hup, d_hup },
    { "Freecam",             "live, in a mission; the camera flies free of your soldier (also the Insert key). WASD fly along the view, mouse turns, Space up, C down, Shift fast, Ctrl slow. Pad: left stick fly, right stick turn, triggers up / down. The weapon is hidden", t_fcam, a_fcam, NULL },
    { "Freecam world",       "live; Frozen = enemies, physics and scripts stand still while you fly. Running = the game goes on around you", t_fcamw, a_fcamw, NULL },
    { "Freecam speed",       "live; 1 = slow, 5 = very fast (Shift makes it 4x faster)", t_fcams, a_fcams, NULL },
    { "Map editor",          "live, with the free camera on: Numpad 2 puts an enemy soldier 6 steps in front of the camera, Numpad 3 a friendly one, Numpad 7 takes the last one back, Numpad 4 kills the soldier in the crosshair, Numpad 6 clears the saved list. Placements are saved per mission in mods\\maps and come back by themselves when the mission starts", t_edit, a_edit, NULL },
    { "Game crosshair",      "live; Hide removes the game's own aiming mark (the scope's stays)", t_xhair, a_xhair, NULL },
    { "Explosion light",     "live; every explosion (grenades, rockets, tank shells, barrels) lights up the ground, walls and soldiers around it with a warm flash that fades in about a second. Walls in between keep their side dark. Costs nothing while nothing explodes. Low / Normal / High = weaker / stronger light", t_xl, a_xl, NULL },
    { "Explosion size",      "live; grenades, rockets, tank shells, barrels get a bigger fireball, smoke and debris. The blast damage is not changed", t_expsz, a_expsz, NULL },
    { "Air strike blast size", "live; the size of the explosions of the air strike (fireball, smoke, debris) while it drops, whatever Explosion size says. x1 = the game's own size, x8 = the default. The blast damage is not changed", t_asb, a_asb, NULL },
    { "Blood amount",        "applies in a mission", t_blood, a_blood, NULL },
    { "Blood colour",        "applies in a mission", t_bcol, a_bcol, NULL },
    { "Blood hue",           "applies in a mission", t_bhue, a_bhue, NULL, blood_is_custom, "choose Custom first", sw_blood },
    { "Blood saturation",    "applies in a mission", t_bsat, a_bsat, NULL, blood_is_custom, "choose Custom first", sw_blood },
    { "Blood brightness",    "applies in a mission", t_bbri, a_bbri, NULL, blood_is_custom, "choose Custom first", sw_blood },
    { "Blood style",         "3D = real animated blood puffs that drift and evaporate (replaces Blood amount)", t_bstyle, a_bstyle, NULL },
    { "Blood puff amount",   "live; how many blood particles each hit throws (Blood style 3D / Blood mist)", t_pamt, a_pamt, NULL, puff_is_on, "choose Blood style 3D first" },
    { "Blood puff size",     "live; the size of the blood puffs (Blood style 3D / Blood mist)", t_psize, a_psize, NULL, puff_is_on, "choose Blood style 3D first" },
    { "Blood pattern",       "live; the shape of the splash: Random mixes burst, jet and fan (Blood style 3D)", t_ppat, a_ppat, NULL, puff_is_on, "choose Blood style 3D first" },
    { "Blood jet",           "live; blood that leaves the far side of the body along the bullet's line: Off / Short / Normal / Long (Blood style 3D)", t_pjet, a_pjet, NULL, puff_is_on, "choose Blood style 3D first" },
    { "Blood duration",      "seconds the spray stays; Auto = by amount", t_btime, a_btime, NULL },
    { "Keep corpses", "bodies that stay on the ground", t_keep, a_keep, NULL },
    { "Corpse fix (60 Hz physics)", "live; On stops dead bodies flying into the air at high frame rates, but it can freeze or crash the game. Off: bodies may fly, no freeze", t_c60, a_c60, NULL },
    { "Screen blood",       "layered blood on the edges of your view when you are hurt: more hits, more blood; fades 3 s after the last hit", t_sblood, a_sblood, NULL },
    { "Damage direction",   "the mark that points to where a hit came from: Original or a style picture (add your own PNG to mods\\recomp\\screenfx\\hit). Changes live", t_hitst, a_hitst, NULL, NULL, NULL, NULL, game_hitstyle_draw },
    { "Damage direction opacity", "live; how solid the damage direction mark is (100% = full)", t_hitop, a_hitop, NULL },
    { "Blood stains",        "live; blood on walls and floor when a soldier is hit, when one dies and when you are hurt. Low = deaths only", t_stain, a_stain, NULL },
    { "Stain limit",         "how many blood stains and bullet holes stay on the walls and floor before the oldest start to vanish (the game itself keeps 100). More = longer-lasting blood but a little less speed when it fills up. Applies at the next level load", t_stnodes, a_stnodes, game_stain_nodes_pending },
    { "Screen dirt",         "dust and dirt on your view when an explosion is near", t_sdirt, a_sdirt, NULL },
    { "Rain",                "the game's own rain; Off = none, and the rows below are greyed out", t_rain, a_rain, NULL, NULL },
    { "Screen rain",         "raindrops on your view while you are out in the rain", t_srain, a_srain, NULL, rain_is_on, "turn Rain on first" },
    { "Screen rain style",   "Water lens = real drops that bend the picture, slide and merge; Classic = the old flat drops", t_srainst, a_srainst, NULL, rain_is_on, "turn Rain on first" },
    { "Rain drop size",      "size of the water drops on your view (Water lens style)", t_lsize, a_lsize, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain drop amount",    "how many drops gather on your view", t_lamt, a_lamt, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain drop speed",     "how fast the big drops run down", t_lspd, a_lspd, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain drop bending",   "how strongly a drop bends the picture behind it", t_lbend, a_lbend, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Clear circle",        "a circle in the middle of the screen that stays free of drops; the number is its size", t_lcirc, a_lcirc, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain fine mist",      "the tiny droplets that sit between the big drops (0 = none)", t_lmist, a_lmist, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain highlight",      "how bright the shine on each drop is", t_lhi, a_lhi, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain edge dark",      "how dark the rim round each drop is", t_ledge, a_ledge, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Rain shadow",         "how strong the shadow under each drop is (on the screen)", t_lshad, a_lshad, NULL, rain_is_on, "turn Rain on first", NULL, NULL, v_lens },
    { "Edge fog density",    "strength of condensation around the edges (0 = off)", t_lfog, a_lfog, NULL, NULL, NULL, NULL, NULL, v_lens },
    { "Edge fog width",      "how far the fog extends from the edges (0 = off)", t_lwidth, a_lwidth, NULL, NULL, NULL, NULL, NULL, v_lens },
    { "Rain drop blur",      "softens the image inside each drop (0 = sharp)", t_lblur, a_lblur, NULL, NULL, NULL, NULL, NULL, v_lens },
    { "Snowfall", "Russia and Battle of the Bulge. Controls snow crystals, wind, breath, haze and frost.", t_snow, a_snow, NULL },
    { "Rain amount",         "how much rain falls in the game (a rise applies at the next level load)", t_ramount, a_ramount, game_rain_cfg_pending, rain_is_on, "turn Rain on first" },
    { "Rain size",           "size of the rain particles", t_rsize, a_rsize, NULL, rain_is_on, "turn Rain on first" },
    { "Rain speed",          "how fast the rain falls", t_rspeed, a_rspeed, NULL, rain_is_on, "turn Rain on first" },
    { "FPS counter",         "live",             t_fpsc, a_fpsc, NULL   },
    { "Auto aim",            "Off disables automatic camera tracking of enemy targets. Recoil and scope sway stay active.", t_autoaim, a_autoaim, NULL },
    { "Mouse sensitivity",   "live",             t_sens, a_sens, NULL   },
    { "Invert mouse Y",      "live",             t_inv,  a_inv,  NULL   },
    { "Cutscenes",           "Enter / Space / Esc / A / Start skips", t_cut, a_cut, NULL },
    { "Dump textures",        "restart; PNG or DDS; to mod textures; costs fps while on", t_tdump, a_tdump, p_tdump },
    { "Extract all textures", "live; writes every texture of every mission, plus the shared HUD and menu art, to tex_dump (one folder per mission) in about 15 seconds, without playing each mission. PNG, or DDS when Dump textures is DDS. Needs about 1 GB of free disk space", t_xall, a_xall, NULL },
    { "Replaced textures",    "live: On shows your pictures, Off the game's own", t_tmod, a_tmod, NULL },
    { "Dump sounds (WAV)",     "restart; saves sound effects to sound_dump", t_sdump, a_sdump, p_sdump },
    { "Controls",            "keyboard, mouse and gamepad", t_ctl, a_ctl, NULL },
    { "Grenade macro",       "live; On: hold the grenade key (4 / Up arrow, or the pad's D-pad up) to take the grenade out and pull the pin, release it to throw; your weapon then comes back by itself. Off: the grenade key works as before", t_gmac, a_gmac, NULL },
    { "Button prompts",      "which device the icons follow", t_icm, a_icm, NULL },
    { "Gamepad icons",       "Xbox or PlayStation art", t_ics, a_ics, NULL },
    { "Sprint speed",        "live",             t_spd,  a_spd,  NULL   },
    { "Grenade timer",      "live; a countdown on screen from the moment a grenade is armed until it goes off", t_grtm, a_grtm, NULL },
    { "Health regen",         "live; after 10 s with no damage your health comes back at 2% of full health per second (off by default)", t_hregen, a_hregen, NULL },
    { "Smoke grenades",       "live; you carry one smoke grenade and throw it with its own key (Controls: Smoke grenade, 5 by default). It makes a thick grey cloud for about 24 seconds; enemy bullets aimed at you through it, or while you stand in it, miss more. Enemies still see you, only their aim suffers. On = you start with one, about 1 in 8 of the enemies you kill drops another (a sure drop after 12 kills without one); walk into the grey canister with the orange band to take it, you can hold 3", t_smoke, a_smoke, NULL },
    { "Aim assist",           "On = the game's own: the crosshair is eased slowly toward a nearby enemy by itself, and on the easy difficulties (Recruit, Veteran) the enemies' hit volumes are bigger. x3 ... x10 = the same pull, that many times as fast, with the On hit volumes. Off = you aim alone: no automatic crosshair pull (takes effect at once) and every difficulty uses the normal hit-volume size (Elite / Hero size, from the next level you load or a restart)", t_aasst, a_aasst, NULL },
    { "Menu animations",      "live; the menus' own animations that play when you pick an entry (Singleplayer -> the campaign list, Options ...) make you wait before the next screen shows. Original = as the game does it, Fast = four times quicker, Instant = the next screen shows at once. Works in the main menu and the pause menu", t_manim, a_manim, NULL },
    { "Pause when unfocused", "live; On = the game stops (and goes quiet) while you are in Windows or another program, and goes on when you come back to it. Off = it keeps running in the background", t_pauf, a_pauf, NULL },
    { "Weight",               "live; what you carry makes you heavy: the more ammo, grenades and medkits you hold, the slower you walk and run and the faster the sprint tires you. You speed up again as you shoot, throw and heal. Light / Normal / Realistic = how much (at the full load up to 15% / 30% / 45% slower). Off = no weight", t_weight, a_weight, NULL },
    { "Heal animation",       "live; using a medkit plays a first-person animation and your health rises only when it ends. The animation follows your health: red (under a quarter) = a morphine syrette in the chest; yellow or green but not full = a bandage wrapped round the arm. Off = the instant medkit. Fire, aim and jump are held back while it plays; walking and looking stay", t_heal, a_heal, NULL },
    { "Manual reload",        "live; On = an empty magazine is not reloaded by the game: you press the Reload button yourself. When Auto switch weapon is on, the switch then happens only when the weapon has no rounds left at all (magazine and reserve). Off = the game reloads by itself", t_manrel, a_manrel, NULL },
    { "Armor",                "live; enemies sometimes drop a steel shield: walk into it and a grey layer covers your green health ring; hits wear the armor down before they touch your health. On = about 1 in 4 of the enemies you kill drops one, and a sure drop after 8 kills without one", t_armor, a_armor, NULL },
    { "Kill camera",          "live; when you kill an enemy (the red X) the camera flies beside him, time slows down, you watch him fall, then the camera comes back to you. Long shots = rifles and snipers at 25 m or more; Every kill = any gun at 5 m or more. Use Kill camera chance to make it rarer. Note: some props and ground details have no collision in the game, so the camera can pass through them", t_killcam, a_killcam, NULL },
    { "Adrenaline mode",      "live; Normal = the game's own adrenaline. Dead Eye = with a full meter, activating it slows time to a crawl; every fire press puts a red X where you aim (as many as the magazine holds, up to 12); press the adrenaline button again and the camera turns to each X in order and fires one bullet at each. May have problems (heavy and one-shot guns are not reliable yet): if you hit one, please report it", t_deadeye, a_deadeye, NULL },
    { "Air strike",           "live; aim at a place and press the Air strike key (V, can be changed in Controls): Holt calls headquarters and a plane bombs a line across the mark. One call, ready again after a minute and a half (and after a restart); not under a roof", t_airs, a_airs, NULL },
    { "Air strike timer",       "live; a small countdown on the right side of the screen while the next air strike is not ready (it goes away once it is). Move or resize it in Customize HUD", t_airst, a_airst, NULL, airs_is_on, "turn Air strike on first" },
    { "Combat messages",      "live; ONE switch for all the combat prompts: LOW AMMO (one magazine or less left for the gun in your hands), YOU ARE HURT / GET TO COVER (health under 35%), and the melee counter. Melee counter: when an enemy right next to you stops to strike you with a melee attack, time slows to a crawl for 4 seconds and a prompt shows your melee key (PRESS [KEY] TO ENGAGE). Press it in time: his melee hits on you are cancelled and your next melee hit kills him at once. Miss it and the hit lands as usual. Bullets are never affected. The prompt shows for an enemy who stands within 2.6 m, so it can appear for one who is not going to strike. May have problems: if you hit one (the prompt at the wrong time, time stuck slow, a hit that still lands after you pressed), please describe what happened and report it", t_meleeqte, a_meleeqte, NULL },
    { "Kill camera chance",   "live; how often a kill that qualifies really gets the kill camera: 10% to 100% (works only while Kill camera is on)", t_kcchance, a_kcchance, NULL, killcam_is_on, "turn Kill camera on first" },
    { "Walk in scope",       "live; on = you can walk while a sniper scope is up (the game roots you); off = the game's own behaviour", t_scwalk, a_scwalk, NULL },
    { "Slide", "live; crouch while sprinting = a slide: you keep your speed, crouched, and glide to a stop; the gun tips over", t_slide, a_slide, NULL },
    { "Reload while aiming", "live; Action / Reload while you aim reloads the weapon (1.5 s, no shooting meanwhile) and Aim stays up; no reload animation", t_aimrel, a_aimrel, NULL },
    { "Stamina bar",         "live; Capsule style only: Show = always, Sprint only = appears while you sprint and while it refills, gone when full. The Ring style is never hidden", t_stbar, a_stbar, NULL },
    { "Stamina bar style",   "live; Ring = on the compass' thin black band, grey when idle and yellow while it drains as you sprint, never hidden. Capsule = the vertical bar beside the posture icon", t_stbst, a_stbst, NULL },
    { "Squad marker",         "live; the circled star over your squad mates. Off = not shown", t_sqm, a_sqm, NULL },
    { "Squad marker shape",   "live; Original = the game's star", t_sqs, a_sqs, NULL, NULL, NULL, NULL, NULL, v_sqm },
    { "Squad marker size",    "live", t_sqz, a_sqz, NULL, NULL, NULL, NULL, NULL, v_sqm },
    { "Squad marker opacity", "live", t_sqo, a_sqo, NULL, NULL, NULL, NULL, NULL, v_sqm },
    { "Squad marker colour",  "live; Green = the game's own", t_sqc, a_sqc, NULL, NULL, NULL, NULL, NULL, v_sqm },
    { "Sprint duration",     "seconds before tiring", t_stam, a_stam, NULL },
    { "Rest to recover",     "seconds to get it all back", t_rec, a_rec, NULL },
    { "Language",            "restart; packs in the languages folder", t_lang, a_lang, p_lang },
    { "Frame rate",          "restart",          t_fps,  a_fps,  p_fps  },
    { "Resolution",          "restart",          t_res,  a_res,  p_res  },
    { "Aspect ratio",        "16:10, 16:9, 21:9 and Auto apply during gameplay. Menus stay 16:9. Switching to or from 4:3 requires a restart.", t_asp, a_asp, p_asp },
    { "Fullscreen",          "restart",          t_full, a_full, p_full },
    { "Co-op campaign", "Restart to play the campaign with two players. Enables split-screen pads for this mode.", t_campaign_coop, a_campaign_coop, p_campaign_coop },
    { "Split-screen pads",   "restart; keyboard and mouse = player 1, each gamepad = the next player", t_split, a_split, p_split },
    { "Co-op Player 1 FOV", "Top view, horizontal angle. Default uses the original lens.", t_coop1, a_coop1, NULL },
    { "Co-op Player 2 FOV", "Bottom view, horizontal angle. Default uses the original lens.", t_coop2, a_coop2, NULL },
    { "Co-op names", "Show your teammate's name above their head.", t_coopnames, a_coopnames, NULL },
    { "Cheats: Unlock all missions", "live; every mission can be picked in Mission Select (your save is not changed). Open Mission Select again after turning it on", t_unlock, a_unlock, NULL },
    { "Cheats: Unlimited ammo", "live; the game's own cheat: your weapons never run out of ammo (single player)", t_cammo, a_cammo, NULL },
    { "Cheats: Invincible",  "live; the game's own cheat: you cannot be killed (single player)", t_cgod, a_cgod, NULL },
    { "Cheats: Full adrenaline meter", "in a mission, single player: press to fill the adrenaline meter at once (the game's own cheat; its message says Rally Bar Filled)", t_crally, a_crally, NULL },
    { "Cheats: Kill nemesis", "in a mission, single player: press to kill the nemesis (the boss you have to hunt down) at once (the game's own cheat)", t_crally, a_cnem, NULL },
    { "Cheats: Disable shellshock","live; the game's own cheat: no shellshock (the deafness and blur after a nearby explosion)", t_cshock, a_cshock, NULL },
    { "Layout: HUD editor",  "opens a picture of the screen with a list of the HUD elements: drag them where you want and size them", t_hed, a_hed, NULL },
    { "Layout: Reset all",   "puts every HUD element back to the game's own place and size", t_lrst, a_lrsta, NULL },
    { "HUD: Whole HUD", "live; Hide switches the whole HUD off at once (the game's own and the pieces added by the port), Show brings it back, Auto keeps it away and shows it for 3 s when you throw, reload or change weapon", t_chud, a_chud, NULL },
    { "Mosin steel tone", "Live with Weapon Lighting on. 10% to 100%. Default 55%.", t_mosin_tone, a_mosin_tone, NULL },
    { "Mosin shine", "Live with Weapon Lighting on. 0% to 200%. Default 100%.", t_mosin_shine, a_mosin_shine, NULL },
    { "Mosin shine width", "Live with Weapon Lighting on. 0% to 100%. Default 50%.", t_mosin_width, a_mosin_width, NULL },
    { "Mosin height", "Live with Weapon Lighting on. 0% to 200%. Default 100%.", t_mosin_height, a_mosin_height, NULL },
    { "Mosin AO", "Live with Weapon Lighting on. 0% to 150%. Default 100%.", t_mosin_ao, a_mosin_ao, NULL },
    { "Apply and restart",   "restarts the game", t_apply, a_apply, p_any },
};
#define RS_ROWS ((int)(sizeof k_rows / sizeof k_rows[0]))

/* ---- the categories ---------------------------------------------------------------
 * The first screen lists the categories (and "Apply and restart" at the end); a category shows its own rows. The rows
 * stay in k_rows above; this table says which row belongs where, by name ("HUD: *" = every row starting with "HUD: ").
 * A row that is in no category falls into the last one, so nothing is lost when a row is added. */
#define RS_NCAT 19
#define RS_CATMAX 56
/* the leaf pages (these hold the rows); the groups below decide where each one is shown in the menu */
static const struct { const char *name; const char *rows[RS_CATMAX]; } k_cat_def[RS_NCAT + 1] = {
    /* 0  */ { "Image", { "FOV", "FOV (ADS)", "Anisotropic filtering", "FXAA anti-aliasing", "Gamma", "Contrast", "Brightness", "Saturation", NULL } },
    /* 1  */ { "World", { "Draw distance", "Model detail", "Fog distance", "Parallax", "Ambient occlusion", "Contact shadows", "Specular surfaces", "Sky", "Sky planes", NULL } },
    /* 2  */ { "Display", { "Resolution", "Aspect ratio", "Fullscreen", "Frame rate", "FPS counter", "Shader preload", "Menu animations", "Pause when unfocused", NULL } },
    /* 3  */ { "Screen effects", { "Screen rain", "Screen rain style", "Edge fog density", "Edge fog width", "Rain drop blur", "Rain drop size", "Rain drop amount", "Rain drop speed", "Rain drop bending", "Rain fine mist", "Rain highlight", "Rain edge dark", "Rain shadow", "Clear circle",
                    "Screen blood", "Screen dirt", "Damage direction", "Damage direction opacity", "Motion blur", "Lens flare", "Starburst", "Light dazzle", "Lens dirt", "Screen filter", "Filter strength", NULL } },
    /* 4  */ { "Blood", { "Blood amount", "Blood colour", "Blood hue", "Blood saturation", "Blood brightness",
                   "Blood style", "Blood puff amount", "Blood puff size", "Blood pattern", "Blood flow", "Wall blood size", "Blast blood stain", "Blood pools", "Blood jet", "Blood duration", "Keep corpses", "Dismemberment", "Gibs", "Corpse fix (60 Hz physics)", "Blood stains", "Stain limit", NULL } },
    /* 5  */ { "Weather", { "Rain", "Rain amount", "Rain size", "Rain speed", "Snowfall", NULL } },
    /* 6  */ { "Explosions", { "Explosion size", "Air strike blast size", "Explosion light", NULL } },
    /* 7  */ { "Weapon", { "Weapon Lighting", "Mosin steel tone", "Mosin shine", "Mosin shine width", "Mosin height", "Mosin AO", "Weapon blood", "Weapon dust", "Weapon rain", "Weapon rain style", "Automatic fire speed", "Auto switch weapon", "Manual reload", "Reload while aiming", "Weapon recoil", "Weapon mounting",
                    "Gun sway", "Gun sway strength", "Scope sway", "Scope sway strength", "Walk in scope", "Aim assist", NULL } },
    /* 8  */ { "Combat", { "Damage mode", "Armor", "Kill camera", "Kill camera chance", "Adrenaline mode", "Air strike", "Air strike timer", "Combat messages", "Enemy grenades", "Enemy grenade icon", "Enemy count (heavy)", "Smoke grenades", NULL } },
    /* 9  */ { "Movement", { "Sprint speed", "Sprint duration", "Rest to recover", "Slide", "Auto lean", "Weight", "Camera shake", NULL } },
    /* 10 */ { "Other", { "Heal animation", "Pickup glow", "Player body", "Third person", "Third person aiming", "Third person distance", "Third person distance (ADS)", "Third person sideways", "Third person height", "Third person FOV", "Third person FOV (ADS)", "Gun hold: *", "Body back", "Body sideways", "Body height", NULL } },
    /* 11 */ { "HUD elements", { "HUD: *", "Grenade timer", "Stamina bar", "Stamina bar style",
                                "Squad marker", "Squad marker shape", "Squad marker size", "Squad marker opacity", "Squad marker colour", NULL } },
    /* 12 */ { "Crosshair and hit marker", { "Hit marker", "Hit marker style", "Hit marker opacity", "Crosshair system", "Crosshair style", "Crosshair size", "Crosshair opacity", "Crosshair colour", "Crosshair dot", "Crosshair dot colour", "Game crosshair", NULL } },
    /* 13 */ { "Customize HUD", { "Layout: *", NULL } },
    /* 14 */ { "Audio", { "HRTF", "Echo", "Echo: dialogue", "Echo: music", "Echo: effects", "Bullet whiz", "Holt voice", "Holt voice volume", "Pain sounds", "Pain volume", "Breathing sound", "Breathing volume", "Plane sounds", NULL } },
    /* 15 */ { "Controls", { "Controls", "Button prompts", "Gamepad icons", "Auto aim", "Mouse sensitivity", "Invert mouse Y",
                    "Grenade macro", "Co-op campaign", "Split-screen pads", "Co-op Player 1 FOV", "Co-op Player 2 FOV", "Co-op names", NULL } },
    /* 16 */ { "Mods and tools", { "Freecam", "Freecam world", "Freecam speed", "Map editor", "Replaced textures", "Dump textures", "Extract all textures", "Dump sounds (WAV)", NULL } },
    /* 17 */ { "Cheats", { "Cheats: *", "Health regen", "Super Accuracy", "Squad mates", "Friendly fire", NULL } },
    /* 18 */ { "General", { "Menu language", "Mouse cursor", "Value style", "Language", "Cutscenes", NULL } },
    { "Search results", { NULL } },
};
#define RS_SEARCH RS_NCAT
/* the groups: the first screen lists these; a group with one leaf opens that page straight away, one with
 * several shows its leaves as a second list. */
#define RS_NGRP 9
static const struct { const char *name; int n; int leaf[4]; } k_grp_def[RS_NGRP] = {
    { "Video",          3, { 0, 1, 2 } },
    { "Effects",        4, { 3, 4, 5, 6 } },
    { "Gameplay",       4, { 7, 8, 9, 10 } },
    { "HUD",            3, { 11, 12, 13 } },
    { "Audio",          1, { 14 } },
    { "Controls",       1, { 15 } },
    { "Mods and tools", 1, { 16 } },
    { "Cheats",         1, { 17 } },
    { "General",        1, { 18 } },
};
static int s_grp = -1;               /* the open group (its list of leaves), -1 = the list of groups */
static int s_grp_back;               /* the group list's selection while a group is open */
static int rs_grp_of_leaf(int c)
{
    int g, k;
    for (g = 0; g < RS_NGRP; g++)
        for (k = 0; k < k_grp_def[g].n; k++)
            if (k_grp_def[g].leaf[k] == c)
                return g;
    return -1;
}
static int s_cat_idx[RS_NCAT + 1][RS_ROWS], s_cat_n[RS_NCAT + 1];
static int s_cat_built, s_apply_row = -1;
static int s_cat = -1;               /* the open category, -1 = the list of categories */
static int s_cat_back;               /* the list's selection while a category is open */

static void a_apply(int d);
static void rs_build_cats(void)
{
    int placed[RS_ROWS], c, i, k;
    if (s_cat_built)
        return;
    s_cat_built = 1;
    memset(placed, 0, sizeof placed);
    if (GetFileAttributesA("mods\\recomp\\Mosin_V4\\weapon.bin") == INVALID_FILE_ATTRIBUTES)
        for (i=0; i<RS_ROWS; ++i)
            if (!strncmp(k_rows[i].name,"Mosin ",6)) placed[i]=1;
    for (i = 0; i < RS_ROWS; i++)
        if (k_rows[i].adj == a_apply)
            s_apply_row = i;
    for (c = 0; c < RS_NCAT; c++) {
        s_cat_n[c] = 0;
        for (k = 0; k_cat_def[c].rows[k]; k++) {
            const char *nm = k_cat_def[c].rows[k];
            size_t L = strlen(nm);
            int star = L && nm[L - 1] == '*';
            for (i = 0; i < RS_ROWS; i++) {
                int hit = star ? !strncmp(k_rows[i].name, nm, L - 1) : !strcmp(k_rows[i].name, nm);
                if (hit && !placed[i] && i != s_apply_row && s_cat_n[c] < RS_CATMAX) {
                    placed[i] = 1;
                    s_cat_idx[c][s_cat_n[c]++] = i;
                    if (!star)
                        break;
                }
            }
        }
    }
    for (i = 0; i < RS_ROWS; i++)
        if (!placed[i] && i != s_apply_row && s_cat_n[18] < RS_CATMAX) {     /* 18 = General */
            s_cat_idx[18][s_cat_n[18]++] = i;
            fprintf(stderr, "[SETTINGS] row '%s' is in no category, put under General\n", k_rows[i].name);
        }
}

static int s_reconnect_menu;
/* a row with a vis() that answers 0 is left out of its category's list (the crosshair's sub-rows) */
static int rs_n(void)
{
    int k, n = 0;
    rs_build_cats();
    if (s_reconnect_menu) return 2;
    if (s_cat < 0)
        return s_grp < 0 ? RS_NGRP + 1 : k_grp_def[s_grp].n;
    for (k = 0; k < s_cat_n[s_cat]; k++) {
        const RsRow *R = &k_rows[s_cat_idx[s_cat][k]];
        if (!R->vis || R->vis())
            n++;
    }
    return n;
}
static const RsRow *rs_rowp(int i)
{
    int k;
    for (k = 0; k < s_cat_n[s_cat]; k++) {
        const RsRow *R = &k_rows[s_cat_idx[s_cat][k]];
        if (R->vis && !R->vis())
            continue;
        if (i-- == 0)
            return R;
    }
    return &k_rows[s_cat_idx[s_cat][0]];
}

/* ---- sliders -----------------------------------------------------------------
 * A row with more than two values (not On / Off) shows a slider beside its value: drag the handle or click the track with the
 * mouse. Left / Right and the pad still step the row as before. The table names the row, gives the position of its current
 * value (0 .. n-1) and the number of values; the slider moves by calling the row's own adj() one step at a time until the
 * position matches, so the rows keep all their own rules. Rows not in the table (On / Off rows, restart rows, special
 * lists) show no slider. */
typedef struct { const char *name; int (*pos)(void); int n; } RsSlider;

static int rs_clampi(int v, int n)    { return v < 0 ? 0 : v > n - 1 ? n - 1 : v; }
#define RS_POS(fn, n_, expr) static int fn(void) { return rs_clampi((int)(expr), (n_)); }
RS_POS(sp_gam,    21, g_gpu_gamma / 5)
RS_POS(sp_con,    21, g_gpu_contrast / 5)
RS_POS(sp_bri,    21, g_gpu_brightness / 5)
RS_POS(sp_sat,    21, g_gpu_saturation / 5)
RS_POS(sp_fov,    19, (game_fov_get() - 50.0f) / 5.0f + 0.5f)
RS_POS(sp_adsfov, 19, (game_ads_fov_get() - 50.0f) / 5.0f + 0.5f)
RS_POS(sp_tpc0,  46, (game_third_cam_get(0) - (50)) / 10)
RS_POS(sp_tph0, 101, game_tph_get(0) + 50)
RS_POS(sp_tph1, 101, game_tph_get(1) + 50)
RS_POS(sp_tph2, 101, game_tph_get(2) + 50)
RS_POS(sp_tph3, 181, game_tph_get(3) + 90)
RS_POS(sp_tph4, 181, game_tph_get(4) + 90)
RS_POS(sp_tph5, 361, game_tph_get(5) + 180)
RS_POS(sp_tpc1,  26, (game_third_cam_get(1) - (50)) / 10)
RS_POS(sp_tpc2,  41, (game_third_cam_get(2) - (-100)) / 5)
RS_POS(sp_tpc3,  31, (game_third_cam_get(3) - (-50)) / 5)
RS_POS(sp_tpc4,  19, (tpc_fov(4) - 50) / 5)
RS_POS(sp_tpc5,  19, (tpc_fov(5) - 50) / 5)
RS_POS(sp_draw,   19, (game_draw_get() - 1.0f) / 0.5f + 0.5f)
RS_POS(sp_fog,    19, (nv2a_fog_mult_get() - 1.0f) / 0.5f + 0.5f)
RS_POS(sp_lod,     5, game_lod_get())
RS_POS(sp_fire,    4, game_fire_get())
RS_POS(sp_aniso,   5, g_gpu_aniso >= 16 ? 4 : g_gpu_aniso >= 8 ? 3 : g_gpu_aniso >= 4 ? 2 : g_gpu_aniso >= 2 ? 1 : 0)
RS_POS(sp_plx,     4, g_gpu_parallax)
RS_POS(sp_ao,      4, g_gpu_ao)
RS_POS(sp_cs,      4, g_gpu_cs)
RS_POS(sp_xl,      4, g_gpu_xl)
RS_POS(sp_sh,      4, g_gpu_spec)
RS_POS(sp_mblur,   5, g_gpu_mb)
RS_POS(sp_sfm,     8, g_gpu_filter)
RS_POS(sp_sfs,     3, g_gpu_filter_str)
RS_POS(sp_sqs,     4, g_sqm_shape)
RS_POS(sp_sqz,    11, (g_sqm_size - 50) / 10)
RS_POS(sp_sqo,     9, (g_sqm_op - 20) / 10)
RS_POS(sp_sqc,     5, g_sqm_col)
RS_POS(sp_blood,   4, game_blood_get())
RS_POS(sp_bcol,    4, game_blood_color_get())
RS_POS(sp_bhue,   36, game_blood_hue_get() / 10)
RS_POS(sp_bsat,   21, game_blood_sat_get() / 5)
RS_POS(sp_bbri,   19, (game_blood_bright_get() - 10) / 5)
RS_POS(sp_pamt,    6, blood_puff_opt_get(0))
RS_POS(sp_psize,   5, blood_puff_opt_get(1))
RS_POS(sp_ppat,    4, blood_puff_opt_get(2))
RS_POS(sp_pjet,    4, blood_puff_opt_get(3))
RS_POS(sp_stain,   4, game_stain_get())
RS_POS(sp_sblood,  4, recomp_screenfx_get(0))
RS_POS(sp_sdirt,   4, recomp_screenfx_get(1))
RS_POS(sp_srain,   4, recomp_screenfx_get(2))
RS_POS(sp_srainst, 2, recomp_screenfx_rain_style_get())
RS_POS(sp_wlens, 2, nv2a_gpu_weapon_lens_get())
RS_POS(sp_lsize, 11, lens_water_param_get(0))
RS_POS(sp_lamt,  11, lens_water_param_get(1))
RS_POS(sp_lspd,  11, lens_water_param_get(2))
RS_POS(sp_lbend, 11, lens_water_param_get(3))
RS_POS(sp_lcirc, 21, lens_water_param_get(4))
RS_POS(sp_lmist, 11, lens_water_param_get(5))
RS_POS(sp_lhi,   11, lens_water_param_get(6))
RS_POS(sp_ledge, 11, lens_water_param_get(7))
RS_POS(sp_lshad, 11, lens_water_param_get(8))
RS_POS(sp_lfog, 11, lens_water_param_get(9))
RS_POS(sp_lwidth, 11, lens_water_param_get(10))
RS_POS(sp_lblur, 11, lens_water_param_get(11))
RS_POS(sp_snow, 9, snow_level)
RS_POS(sp_ramount, 4, game_rain_cfg_get(0))
RS_POS(sp_rsize,   4, game_rain_cfg_get(1))
RS_POS(sp_rspeed,  4, game_rain_cfg_get(2))
RS_POS(sp_ecnt,    5, game_ec_get() - 1)
RS_POS(sp_frnd,    3, game_friends_get())
RS_POS(sp_egren,   4, game_egren_get())
RS_POS(sp_autosw,  3, game_autoswitch_get())
RS_POS(sp_spre,    2, nv2a_gpu_shader_preload_get())
RS_POS(sp_spl,     4, g_gpu_planes)
RS_POS(sp_splv,   16, g_planes_vol / 10)
RS_POS(sp_armor,   2, game_armor_get())
RS_POS(sp_heal,    2, game_heal_get())
RS_POS(sp_weight,  4, game_weight_get())
RS_POS(sp_manim,   3, game_menuanim_get())
RS_POS(sp_pauf,    2, game_pauseunf_get())
RS_POS(sp_aasst,  10, game_aimassist_get())
RS_POS(sp_smoke,   2, game_smoke_get())
RS_POS(sp_killcam, 3, game_killcam_get())
RS_POS(sp_kcchance,10, game_killcamchance_get() / 10 - 1)
RS_POS(sp_echo,    4, apu_echo_get())
RS_POS(sp_hps,     4, apu_surround_get())
RS_POS(sp_edia,   31, apu_echo_cls_get(0) / 10)
RS_POS(sp_emus,   31, apu_echo_cls_get(1) / 10)
RS_POS(sp_efx,    31, apu_echo_cls_get(2) / 10)
RS_POS(sp_whiz,    4, game_whiz_get())
RS_POS(sp_painv,  10, game_painvol_get() / 10 - 1)
RS_POS(sp_breathv,10, game_breathvol_get() / 10 - 1)
RS_POS(sp_holtv,  10, game_holtvol_get() / 10 - 1)
RS_POS(sp_swayst,  5, game_swaystr_get() - 1)
RS_POS(sp_wlight,  4, game_weaponlight_get())
RS_POS(sp_mosin_tone,91,g_mosin_tone-10)
RS_POS(sp_mosin_shine,201,g_mosin_shine-0)
RS_POS(sp_mosin_width,101,g_mosin_width-0)
RS_POS(sp_mosin_height,201,g_mosin_height-0)
RS_POS(sp_mosin_ao,151,g_mosin_ao-0)
RS_POS(sp_lflare,  21, g_light_fx[0] / 10)
RS_POS(sp_lstar,   21, g_light_fx[2] / 10)
RS_POS(sp_ldazzle, 21, g_light_fx[4] / 10)
RS_POS(sp_ldirt,   21, g_light_fx[3] / 10)
RS_POS(sp_wblood,  4, game_weapondirt_get(0))
RS_POS(sp_wdust,   4, game_weapondirt_get(1))
RS_POS(sp_wrain,   4, game_weapondirt_get(2))
RS_POS(sp_gswayst, 5, game_gunswaystr_get() - 1)
RS_POS(sp_alean,   4, game_autolean_get())
RS_POS(sp_recoil,  4, game_recoil_get())
RS_POS(sp_cbob,    4, game_cambob_get())
RS_POS(sp_fcams,   5, game_freecamspeed_get() - 1)
RS_POS(sp_expsz,   5, game_expsize_get())
RS_POS(sp_asb,     7, game_asblast_get())
RS_POS(sp_sens,   50, mkb_get_sens() * 10.0 - 0.5)
RS_POS(sp_spd,    31, (mkb_get_sprint_speed() - 1.0f) * 10.0f + 0.5f)
RS_POS(sp_cut,     3, game_cutscene_mode_get())
RS_POS(sp_icm,     3, mkb_get_icon_mode())
RS_POS(sp_ics,     5, mkb_get_icon_style())
RS_POS(sp_stbar,   3, game_stambar_get())
RS_POS(sp_chud,    3, game_cheat_nohud_get())
static int sp_lx(void)  { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); return rs_clampi((x + 320 + 2) / 4, 161); }
static int sp_ly(void)  { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); return rs_clampi((y + 240 + 2) / 4, 121); }
static int sp_lsz(void) { int x, y, p; hudlay_get(s_lsel, &x, &y, &p); return rs_clampi((p - 25 + 2) / 5, 56); }

static const RsSlider k_sliders[] = {
    { "Mosin steel tone", sp_mosin_tone, 91 },
    { "Mosin shine", sp_mosin_shine, 201 },
    { "Mosin shine width", sp_mosin_width, 101 },
    { "Mosin height", sp_mosin_height, 201 },
    { "Mosin AO", sp_mosin_ao, 151 },
    { "Gun hold: sideways", sp_tph0, 101 },
    { "Gun hold: forward", sp_tph1, 101 },
    { "Gun hold: height", sp_tph2, 101 },
    { "Gun hold: turn", sp_tph3, 181 },
    { "Gun hold: muzzle up", sp_tph4, 181 },
    { "Gun hold: roll", sp_tph5, 361 },
    { "Third person distance", sp_tpc0, 46 },
    { "Third person distance (ADS)", sp_tpc1, 26 },
    { "Third person sideways", sp_tpc2, 41 },
    { "Third person height", sp_tpc3, 31 },
    { "Third person FOV", sp_tpc4, 19 },
    { "Third person FOV (ADS)", sp_tpc5, 19 },
    { "Gamma", sp_gam, 21 }, { "Contrast", sp_con, 21 }, { "Brightness", sp_bri, 21 }, { "Saturation", sp_sat, 21 },
    { "FOV", sp_fov, 19 }, { "FOV (ADS)", sp_adsfov, 19 }, { "Draw distance", sp_draw, 19 }, { "Fog distance", sp_fog, 19 },
    { "Model detail", sp_lod, 5 }, { "Automatic fire speed", sp_fire, 4 }, { "Anisotropic filtering", sp_aniso, 5 },
    { "Parallax", sp_plx, 4 }, { "Ambient occlusion", sp_ao, 4 }, { "Contact shadows", sp_cs, 4 }, { "Explosion light", sp_xl, 4 }, { "Specular surfaces", sp_sh, 4 },
    { "Motion blur", sp_mblur, 5 }, { "Screen filter", sp_sfm, 8 }, { "Filter strength", sp_sfs, 3 },
    { "Squad marker shape", sp_sqs, 4 }, { "Squad marker size", sp_sqz, 11 }, { "Squad marker opacity", sp_sqo, 9 }, { "Squad marker colour", sp_sqc, 5 },
    { "Blood amount", sp_blood, 4 }, { "Blood colour", sp_bcol, 4 }, { "Blood hue", sp_bhue, 36 }, { "Blood saturation", sp_bsat, 21 },
    { "Blood brightness", sp_bbri, 19 }, { "Blood puff amount", sp_pamt, 6 }, { "Blood puff size", sp_psize, 5 }, { "Blood pattern", sp_ppat, 4 }, { "Blood jet", sp_pjet, 4 },
    { "Rain drop size", sp_lsize, 11 }, { "Rain drop amount", sp_lamt, 11 }, { "Rain drop speed", sp_lspd, 11 }, { "Rain drop bending", sp_lbend, 11 }, { "Rain fine mist", sp_lmist, 11 }, { "Rain highlight", sp_lhi, 11 }, { "Rain edge dark", sp_ledge, 11 }, { "Rain shadow", sp_lshad, 11 }, { "Clear circle", sp_lcirc, 21 },
    { "Edge fog density", sp_lfog, 11 }, { "Edge fog width", sp_lwidth, 11 }, { "Rain drop blur", sp_lblur, 11 },
    { "Snowfall", sp_snow, 9 },
    { "Rain amount", sp_ramount, 4 }, { "Rain size", sp_rsize, 4 }, { "Rain speed", sp_rspeed, 4 },
    { "Enemy count (heavy)", sp_ecnt, 5 }, { "Squad mates", sp_frnd, 3 }, { "Enemy grenades", sp_egren, 4 },
    { "Auto switch weapon", sp_autosw, 3 }, { "Shader preload", sp_spre, 2 }, { "Sky planes", sp_spl, 4 }, { "Plane sounds", sp_splv, 16 }, { "Armor", sp_armor, 2 }, { "Heal animation", sp_heal, 2 }, { "Weight", sp_weight, 4 }, { "Menu animations", sp_manim, 3 }, { "Pause when unfocused", sp_pauf, 2 },{ "Aim assist", sp_aasst, 10 }, { "Smoke grenades", sp_smoke, 2 },
    { "Kill camera", sp_killcam, 3 }, { "Kill camera chance", sp_kcchance, 10 },
    { "HRTF", sp_hps, 4 }, { "Echo", sp_echo, 4 }, { "Echo: dialogue", sp_edia, 31 }, { "Echo: music", sp_emus, 31 }, { "Echo: effects", sp_efx, 31 },
    { "Bullet whiz", sp_whiz, 4 }, { "Pain volume", sp_painv, 10 }, { "Breathing volume", sp_breathv, 10 }, { "Holt voice volume", sp_holtv, 10 },
    { "Scope sway strength", sp_swayst, 5 }, { "Weapon Lighting", sp_wlight, 4 }, { "Lens flare", sp_lflare, 21 }, { "Starburst", sp_lstar, 21 }, { "Light dazzle", sp_ldazzle, 21 }, { "Lens dirt", sp_ldirt, 21 }, { "Weapon blood", sp_wblood, 4 },
    { "Weapon dust", sp_wdust, 4 }, { "Weapon rain", sp_wrain, 4 }, { "Weapon rain style", sp_wlens, 2 }, { "Gun sway strength", sp_gswayst, 5 }, { "Auto lean", sp_alean, 4 }, { "Weapon recoil", sp_recoil, 4 },
    { "Camera shake", sp_cbob, 4 }, { "Freecam speed", sp_fcams, 5 }, { "Explosion size", sp_expsz, 5 }, { "Air strike blast size", sp_asb, 7 },
    { "Mouse sensitivity", sp_sens, 50 }, { "Sprint speed", sp_spd, 31 }, { "Cutscenes", sp_cut, 3 },
    { "Button prompts", sp_icm, 3 }, { "Gamepad icons", sp_ics, 5 }, { "Stamina bar", sp_stbar, 3 }, { "HUD: Whole HUD", sp_chud, 3 },
};
#define RS_NSLIDERS ((int)(sizeof k_sliders / sizeof k_sliders[0]))

static const RsSlider *rs_slider_of(const RsRow *R)
{
    int i;
    if (!R || !s_slider_ui)
        return NULL;
    for (i = 0; i < RS_NSLIDERS; i++)
        if (!strcmp(k_sliders[i].name, R->name))
            return &k_sliders[i];
    return NULL;
}

static RECT s_sl_rc[RS_ROWS];        /* the track of each visible row's slider (zero = none), unmirrored client coordinates */
static RECT s_def_rc[RS_ROWS];      /* the [ Default ] button of each visible row (zero = none), same coordinates as the sliders */
static int  s_sl_drag = -1;          /* the row whose slider handle is being dragged */

/* Move a row's value to position `want` by its own steps (at most n of them, stops when a step changes nothing). */
static void rs_slider_set(const RsRow *R, const RsSlider *S, int want)
{
    int guard = S->n + 1, cur = S->pos();
    want = rs_clampi(want, S->n);
    while (cur != want && guard-- > 0) {
        int nx;
        R->adj(want > cur ? 1 : -1);
        nx = S->pos();
        if (nx == cur)
            break;
        cur = nx;
    }
}

static void rs_slider_drag(int row, int x)
{
    const RsRow *R = rs_rowp(row);
    const RsSlider *S = rs_slider_of(R);
    RECT t = s_sl_rc[row];
    int w = t.right - t.left, want;
    if (!S || w <= 0 || (R->enabled && !R->enabled()))
        return;
    want = (int)(((double)(x - t.left) / (double)w) * (S->n - 1) + 0.5);
    rs_slider_set(R, S, want);
    InvalidateRect(s_hwnd, NULL, FALSE);
}

/* ---- the window ----------------------------------------------------------- */

static volatile LONG s_open;
static volatile LONG s_inject_b;     /* opened over the Credits screen: press B for the game on close */
static volatile LONG s_ctx_pause;    /* the last screen the game loaded belongs to the pause menu */
static volatile LONG s_quit;
static volatile DWORD s_closed_tick;
static int s_win_mode;               /* F1: a window in the middle of the game; the pause (Y) and Credits entries cover it all */
#define RS_VIS 10                    /* rows on screen at once */
static int   s_sel, s_top;

static int rs_screenfx_open(void)
{
    return s_page == 0 && s_cat >= 0 && !strcmp(k_cat_def[s_cat].name, "Screen effects");
}

/* the cursor is on a squad marker row and the marker is on: its preview goes under the list */
static int rs_sqm_preview(void)
{
    if (s_page != 0 || s_cat < 0 || !g_sqm_on || strcmp(k_cat_def[s_cat].name, "HUD elements") || s_sel >= rs_n())
        return 0;
    return !strncmp(rs_rowp(s_sel)->name, "Squad marker", 12);
}

static int rs_vis(void)
{
    return rs_screenfx_open() || rs_sqm_preview() ? 6 : RS_VIS;
}
static RECT  s_row_rc[RS_ROWS];
static RECT  s_back_rc;

/* Start the game again with the saved settings and end this one: a hidden cmd waits a few seconds
 * (the sound, the window and the log file are released), then runs the same exe in the same folder,
 * RECOMP_RESTARTED makes it open play_log.txt itself (rs_startup). The hidden cmd must not redirect to that file: while a second
 * copy of the game holds it, cmd refuses the redirection and never starts the game. The environment is inherited; the ini wins. */
static void rs_restart_game(void)
{
    WCHAR exe[MAX_PATH], cmd[MAX_PATH * 2 + 96];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf_s(cmd, sizeof cmd / sizeof cmd[0],
               L"cmd.exe /c \"ping -n 4 127.0.0.1 >nul & \"%s\"\"", exe);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    fprintf(stderr, "[SETTINGS] restarting the game\n");
    fflush(stderr);
    /* Keep the temporary co-op profile out of the restarted process. */
    if (s_campaign_coop_run)
        for (size_t i=0; i<sizeof coop_launch/sizeof coop_launch[0]; ++i)
            SetEnvironmentVariableA(coop_launch[i].key, coop_launch[i].prior);
    /* What this run set by itself is decided again by the new one (inherited, rs_campaign_weapons_init would stop at its first
     * test and the map editor would read the test layouts instead of the player's own). */
    if (g_campaign_weapons) {
        SetEnvironmentVariableA("RECOMP_ALL_WEAPONS_1_2", NULL);
        SetEnvironmentVariableA("RECOMP_MP_BAZOOKA_TEST", NULL);
        SetEnvironmentVariableA("RECOMP_LEVELPATCH", NULL);
    }
    if (s_split_run)
        SetEnvironmentVariableA("RECOMP_USB_PADS", NULL);
    SetEnvironmentVariableA("RECOMP_RESTARTED", "1");
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        fflush(stderr);
        {
            extern void diag_clean_exit(void);
            diag_clean_exit();      /* a restart is a clean end: the new run must not see a crash flag */
        }
        TerminateProcess(GetCurrentProcess(), 0);   /* ExitProcess could wait on a thread holding the log lock */
    }
}

static void a_apply(int d)
{
    (void)d;
    if (netplay_active) {
        netplay_key(VK_F10);
        PostMessage(s_hwnd,WM_CLOSE,0,0);
    } else if (p_any())
        rs_restart_game();
}

/* the list of categories: Enter / A / a click opens one (or restarts the game on the last entry) */
/* the Customize HUD page is the open category of the open menu: the game shows all its HUD elements meanwhile */
static void rs_edit_sync(void)
{
    hudlay_edit_set(s_open && s_page == 0 && s_cat >= 0 && !strcmp(k_cat_def[s_cat].name, "Customize HUD"));
}

static void rs_open_cat(int c)
{
    if (c < 0 || c >= RS_NCAT || !s_cat_n[c])
        return;
    s_cat_back = s_sel;
    s_cat = c;
    rs_edit_sync();
    s_sel = 0;
    s_top = 0;
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void rs_change(int dir)
{
    const RsRow *r;
    if (s_cat < 0) {
        if (s_reconnect_menu) {
            if (s_sel==0) netplay_retry();
            else netplay_key(VK_F10);
            PostMessage(s_hwnd,WM_CLOSE,0,0);
        } else if (s_grp >= 0) {                       /* the leaves of the open group */
            rs_open_cat(k_grp_def[s_grp].leaf[s_sel]);
        } else if (s_sel < RS_NGRP) {
            if (k_grp_def[s_sel].n == 1) {
                rs_open_cat(k_grp_def[s_sel].leaf[0]);
            } else {
                s_grp_back = s_sel;
                s_grp = s_sel;
                s_sel = 0;
                s_top = 0;
                InvalidateRect(s_hwnd, NULL, FALSE);
            }
        } else if (s_apply_row >= 0)
            k_rows[s_apply_row].adj(1);
        return;
    }
    if (s_cat == RS_SEARCH && s_sel >= rs_n()) return;
    r = rs_rowp(s_sel);
    if (r->enabled && !r->enabled())
        return;                         /* greyed out (Rain is Off): nothing to change */
    r->adj(dir);
    rs_save();
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void rs_select_to(int s)
{
    int n = rs_n();
    if (!n) return;
    if (s < 0) s = 0;
    if (s > n - 1) s = n - 1;
    s_sel = s;
    if (s_sel < s_top)
        s_top = s_sel;
    if (s_sel >= s_top + rs_vis())
        s_top = s_sel - rs_vis() + 1;
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void rs_select(int d)
{
    int n = rs_n();
    if (n) rs_select_to((s_sel + d + n) % n);
}

static HFONT rs_font(int h, int weight)
{
    return CreateFontA(-h, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
}

/* ---- the menu's own language ----------------------------------------------------
 * languages\<pack>\recomp_menu.txt (UTF-8) holds "English text|translation" lines for every string this
 * screen draws, and a "#rtl" line for right-to-left languages. With such a pack chosen (the top row, live)
 * the screen is drawn mirrored: text right aligned, rows and columns swapped, Arabic shaped by the system. */
#define RS_MAXTR 512
static struct { char *en, *tr; } s_tr[RS_MAXTR];
static int  s_tr_n;

static void rs_load_menu(int idx)
{
    char path[96], line[512];
    FILE *f;
    int i;
    for (i = 0; i < s_tr_n; i++) {
        free(s_tr[i].en);
        free(s_tr[i].tr);
    }
    s_tr_n = 0;
    s_rtl = 0;
    s_mlang = idx;
    if (idx <= 0 || idx >= s_mlang_n)
        return;
    snprintf(path, sizeof path, "languages\\%s\\recomp_menu.txt", s_mlang_list[idx]);
    f = fopen(path, "rb");
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        char *bar;
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "\xEF\xBB\xBF", 3))
            memmove(line, line + 3, strlen(line + 2));
        if (!strcmp(line, "#rtl")) {
            s_rtl = 1;
            continue;
        }
        bar = strchr(line, '|');
        if (line[0] == '#' || !bar || s_tr_n >= RS_MAXTR)
            continue;
        *bar = 0;
        s_tr[s_tr_n].en = _strdup(line);
        s_tr[s_tr_n].tr = _strdup(bar + 1);
        s_tr_n++;
    }
    fclose(f);
}

static void rs_save(void);

static void t_mlang(char *o, size_t n)
{
    snprintf(o, n, "%s", s_mlang_list[s_mlang]);
    if (o[0] >= 'a' && o[0] <= 'z')
        o[0] -= 32;
}

static void a_mlang(int d)
{
    rs_load_menu((s_mlang + d + s_mlang_n) % s_mlang_n);
    rs_save();
}

static const char *rs_tr(const char *s)
{
    int i;
    if (s_tr_n)
        for (i = 0; i < s_tr_n; i++)
            if (!strcmp(s_tr[i].en, s))
                return s_tr[i].tr;
    return s;
}

static RECT s_find_box;
static WCHAR s_query[48];
static int s_finding, s_prev_cat, s_prev_sel, s_prev_top;
static int rs_matches(const char *name)
{
    WCHAR w[512];
    return MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 512) &&
        FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | NORM_IGNORECASE,
                        w, -1, s_query, -1, NULL, NULL, NULL, 0) >= 0;
}

static void rs_find(void)
{
    if (!*s_query) {
        if (s_cat == RS_SEARCH) {
            s_cat = s_prev_cat;
            s_sel = s_prev_sel;
            s_top = s_prev_top;
            rs_edit_sync();
        }
        return;
    }
    if (s_cat != RS_SEARCH) {
        s_prev_cat = s_cat;
        s_prev_sel = s_sel;
        s_prev_top = s_top;
        s_cat = RS_SEARCH;
        rs_edit_sync();
    }
    s_sel = s_top = s_cat_n[RS_SEARCH] = 0;
    /* Keep the original rows so visibility and controls stay live. */
    for (int c = 0; c < RS_NCAT; ++c)
        for (int k = 0; k < s_cat_n[c]; ++k) {
            int idx = s_cat_idx[c][k];
            const char *name = k_rows[idx].name;
            if (rs_matches(name) || rs_matches(rs_tr(name)))
                s_cat_idx[RS_SEARCH][s_cat_n[RS_SEARCH]++] = idx;
        }
}

static void rs_mirror(RECT *r)
{
    int l = r->left;
    r->left = s_curW - r->right;
    r->right = s_curW - l;
}

static void rs_fill(HDC dc, const RECT *rc, HBRUSH br)
{
    RECT r = *rc;
    if (s_rtl && !s_nomirror)
        rs_mirror(&r);
    FillRect(dc, &r, br);
}

static int rs_has_high(const char *t)
{
    for (; *t; t++)
        if ((unsigned char)*t >= 0x80)
            return 1;
    return 0;
}

static void rs_text(HDC dc, const char *s, RECT *rc, UINT fmt, COLORREF c)
{
    WCHAR w[512];
    RECT r = *rc;
    UINT al = fmt & (DT_CENTER | DT_RIGHT);
    const char *t = rs_tr(s);
    SetTextColor(dc, c);
    if (s_rtl && !s_nomirror) {
        rs_mirror(&r);
        if (al == 0)
            fmt |= DT_RIGHT;
        else if (al == DT_RIGHT)
            fmt &= ~DT_RIGHT;
    }
    if (!MultiByteToWideChar(CP_UTF8, 0, t, -1, w, 512))
        w[0] = 0;
    DrawTextW(dc, w, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX | (s_rtl && rs_has_high(t) ? DT_RTLREADING : 0));
}

/* ---- the Controls page ------------------------------------------------------ */

#define RS_MOUSE1 0x100u
#define RS_WHEEL  0x105u
#define CT_MOVE   4
#define CT_ROWS   (CT_MOVE + MKB_ACT_COUNT + 1)   /* movement, functions, reset */

static int   s_cap;                  /* 0 none, 1 waiting for a key / mouse button, 2 for a pad button */
static int   s_cap_add;              /* the new input is added to the function's others */
static DWORD s_cap_tick;
static RECT  s_crow_rc[CT_ROWS], s_ckey_rc[CT_ROWS], s_cpad_rc[CT_ROWS];

static const char *const k_move_label[4] = { "Move forward", "Move backward", "Strafe left", "Strafe right" };

static const char *ct_label(int r)
{
    if (r < CT_MOVE)
        return k_move_label[r];
    return r < CT_MOVE + MKB_ACT_COUNT ? mkb_action_label(r - CT_MOVE) : "Reset all controls to the defaults";
}

static void ct_key_text(int r, char *o, size_t n)
{
    unsigned short ks[4];
    char one[48];
    int c, i;
    o[0] = 0;
    if (r == CT_ROWS - 1)
        return;
    if (r < CT_MOVE) {
        char one[48];
        mkb_key_label(mkb_move_key(r), one, sizeof one);
        snprintf(o, n, "%s", rs_tr(one));
        return;
    }
    c = mkb_action_keys(r - CT_MOVE, ks);
    if (!c) {
        snprintf(o, n, "-");
        return;
    }
    for (i = 0; i < c; i++) {
        mkb_key_label(ks[i], one, sizeof one);
        if (i)
            strncat_s(o, n, " / ", _TRUNCATE);
        strncat_s(o, n, rs_tr(one), _TRUNCATE);
    }
}

static void ct_pad_text(int r, char *o, size_t n)
{
    signed char pb[2];
    int i;
    o[0] = 0;
    if (r == CT_ROWS - 1)
        return;
    if (r < CT_MOVE) {
        snprintf(o, n, "Left stick");
        return;
    }
    if (!mkb_pad_buttons(r - CT_MOVE, pb)) {
        snprintf(o, n, "-");
        return;
    }
    for (i = 0; i < 2; i++)
        if (pb[i] >= 0) {
            if (o[0])
                strncat_s(o, n, " / ", _TRUNCATE);
            strncat_s(o, n, rs_tr(mkb_pad_label(pb[i])), _TRUNCATE);
        }
}

static void ct_select(int d)
{
    s_csel = (s_csel + d + CT_ROWS) % CT_ROWS;
    if (s_csel < s_ctop)
        s_ctop = s_csel;
    if (s_csel >= s_ctop + RS_VIS)
        s_ctop = s_csel - RS_VIS + 1;
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void ct_begin(int add)
{
    if (s_csel == CT_ROWS - 1) {
        mkb_bindings_reset();
        rs_save();
    } else if (s_csel < CT_MOVE && (s_ccol == 1 || add)) {
        return;                                  /* the stick is fixed; one key per direction */
    } else {
        s_cap = s_ccol == 0 ? 1 : 2;
        s_cap_add = add;
        s_cap_tick = GetTickCount();
    }
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void ct_assign_key(unsigned code)
{
    int r = s_csel, n, i;
    unsigned short ks[4];
    if (code == VK_F12 || code == VK_F1 || code == VK_F2 || code == VK_F11 || code == VK_F9) {     /* screenshot / Recomp Settings / report / fullscreen / textures keys */
        s_cap = 0;
        InvalidateRect(s_hwnd, NULL, FALSE);
        return;
    }
    if (r < CT_MOVE) {
        if (code < 0x100)
            mkb_set_move_key(r, (unsigned short)code);
    } else {
        n = s_cap_add ? mkb_action_keys(r - CT_MOVE, ks) : 0;
        for (i = 0; i < n; i++)
            if (ks[i] == code)
                break;
        if (i == n && n < 4)
            ks[n++] = (unsigned short)code;
        mkb_action_set_keys(r - CT_MOVE, ks, n);
    }
    s_cap = 0;
    rs_save();
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void ct_assign_pad(int pb)
{
    signed char cur[2];
    int a = s_csel - CT_MOVE;
    if (a >= 0 && a < MKB_ACT_COUNT) {
        mkb_pad_buttons(a, cur);
        if (s_cap_add && cur[0] >= 0 && cur[0] != pb) {
            cur[1] = (signed char)pb;
        } else {
            cur[0] = (signed char)pb;
            cur[1] = -1;
        }
        mkb_action_set_pad(a, cur);
        rs_save();
    }
    s_cap = 0;
    InvalidateRect(s_hwnd, NULL, FALSE);
}

static void ct_clear(void)
{
    int a = s_csel - CT_MOVE;
    signed char none[2] = { -1, -1 };
    if (s_csel < CT_MOVE) {
        if (s_ccol == 0)
            mkb_set_move_key(s_csel, 0);
    } else if (a < MKB_ACT_COUNT) {
        if (s_ccol == 0)
            mkb_action_set_keys(a, NULL, 0);
        else
            mkb_action_set_pad(a, none);
    }
    s_cap = 0;
    rs_save();
    InvalidateRect(s_hwnd, NULL, FALSE);
}

/* The one navigation the keyboard, the mouse and the pad share: 1 up, 2 down, 3 left, 4 right. */
static void rs_nav(int dir)
{
    if (s_cap)
        return;
    if (s_rtl && dir >= 3)                      /* mirrored screen: the physical left is the "next" side */
        dir = 7 - dir;
    if (s_page == 0) {
        if (dir == 1) rs_select(-1);
        else if (dir == 2) rs_select(1);
        else if (s_cat >= 0 || dir == 4) rs_change(dir == 3 ? -1 : 1);    /* the list of categories: Right opens, Left does nothing */
    } else if (dir <= 2) {
        ct_select(dir == 1 ? -1 : 1);
    } else {
        s_ccol = dir == 3 ? 0 : 1;
        InvalidateRect(s_hwnd, NULL, FALSE);
    }
}

static void rs_activate(void)
{
    if (s_cap)
        return;
    if (s_page == 0)
        rs_change(1);
    else
        ct_begin(0);
}

static void rs_back(void)
{
    if (s_cap) {
        s_cap = 0;
        InvalidateRect(s_hwnd, NULL, FALSE);
    } else if (s_page == 1 || s_page == 2) {
        s_page = 0;
        InvalidateRect(s_hwnd, NULL, FALSE);
    } else if (s_cat == RS_SEARCH || s_finding) {
        s_finding = 0;
        *s_query = 0;
        rs_find();
        InvalidateRect(s_hwnd, NULL, FALSE);
    } else if (s_cat >= 0) {
        s_cat = -1;
        rs_edit_sync();
        s_sel = s_cat_back;
        s_top = s_sel >= RS_VIS ? s_sel - RS_VIS + 1 : 0;
        InvalidateRect(s_hwnd, NULL, FALSE);
    } else if (s_grp >= 0) {                    /* from a group's leaves back to the list of groups */
        s_grp = -1;
        s_sel = s_grp_back;
        s_top = s_sel >= RS_VIS ? s_sel - RS_VIS + 1 : 0;
        InvalidateRect(s_hwnd, NULL, FALSE);
    } else {
        PostMessage(s_hwnd, WM_CLOSE, 0, 0);
    }
}

/* the mouse wheel: one row up or down, no wrapping (the pages with rows) */
static void rs_wheel(int up)
{
    if (s_page == 0) {
        rs_select_to(s_sel + (up ? -1 : 1));
    } else {
        int s = s_csel + (up ? -1 : 1);
        if (s < 0) s = 0;
        if (s > CT_ROWS - 1) s = CT_ROWS - 1;
        s_csel = s;
        if (s_csel < s_ctop)
            s_ctop = s_csel;
        if (s_csel >= s_ctop + RS_VIS)
            s_ctop = s_csel - RS_VIS + 1;
        InvalidateRect(s_hwnd, NULL, FALSE);
    }
}

/* The slider at the side of the list: drag its handle (or click the track) to scroll through the rows with the
 * mouse alone. Coordinates are the unmirrored ones; rs_fill mirrors them for a right-to-left language. */
static RECT s_trk_rc, s_trk_hit;     /* the track, and a wider area that takes the mouse */
static int  s_trk_total, s_trk_vis, s_trk_on, s_drag;

static void rs_scrollbar(HDC mem, int x, int top, int hgt, int total, int first, int vis)
{
    RECT tr = { x, top, x + 10, top + hgt }, th;
    HBRUSH br;
    int th_h, span;
    s_trk_on = total > vis;
    if (!s_trk_on) {
        memset(&s_trk_rc, 0, sizeof s_trk_rc);
        memset(&s_trk_hit, 0, sizeof s_trk_hit);
        return;
    }
    s_trk_rc = tr;
    s_trk_hit = tr;
    s_trk_hit.left -= 14; s_trk_hit.right += 14;
    s_trk_total = total;
    s_trk_vis = vis;
    br = CreateSolidBrush(RGB(44, 40, 38));
    rs_fill(mem, &tr, br);
    DeleteObject(br);
    th_h = hgt * vis / total;
    if (th_h < 36)
        th_h = 36;
    span = hgt - th_h;
    th.left = tr.left; th.right = tr.right;
    th.top = top + (total > vis ? span * first / (total - vis) : 0);
    th.bottom = th.top + th_h;
    br = CreateSolidBrush(s_drag ? RGB(235, 90, 70) : RGB(200, 40, 34));
    rs_fill(mem, &th, br);
    DeleteObject(br);
}

/* the handle follows the mouse: y (client) -> first visible row, the selection stays inside the window */
static void rs_drag_to(int y)
{
    int hgt = s_trk_rc.bottom - s_trk_rc.top, th_h = hgt * s_trk_vis / s_trk_total, span, first, *top, *sel, total;
    if (th_h < 36)
        th_h = 36;
    span = hgt - th_h;
    if (!s_trk_on || span <= 0)
        return;
    first = (int)(((double)(y - s_trk_rc.top - th_h / 2) / span) * (s_trk_total - s_trk_vis) + 0.5);
    total = s_trk_total;
    top = s_page == 1 ? &s_ctop : &s_top;
    sel = s_page == 1 ? &s_csel : &s_sel;
    if (first < 0) first = 0;
    if (first > total - s_trk_vis) first = total - s_trk_vis;
    *top = first;
    if (*sel < first) *sel = first;
    if (*sel >= first + s_trk_vis) *sel = first + s_trk_vis - 1;
    InvalidateRect(s_hwnd, NULL, FALSE);
}

/* The restart button in the red band, on every page: a player who changed something never has to walk back to the
 * top. The first click arms it (so a stray click in a mission does not end the game), the second one restarts. */
static RECT  s_rst_rc;
static DWORD s_rst_arm;              /* tick of the first click, 0 = not armed */

static void rs_paint_restart(HDC mem, int W, int H, HFONT fsmall)
{
    HFONT old = (HFONT)SelectObject(mem, fsmall);
    int armed = s_rst_arm && GetTickCount() - s_rst_arm < 3000u;
    s_rst_rc.left = W / 2; s_rst_rc.right = W - W / 12;
    s_rst_rc.top = H / 20 + 3; s_rst_rc.bottom = H / 20 + H / 20 + 3;
    rs_text(mem, armed ? "[ Click again to restart ]" : "[ Restart game ]", &s_rst_rc, DT_RIGHT | DT_VCENTER,
            armed ? RGB(255, 235, 150) : p_any() ? RGB(255, 205, 90) : RGB(240, 215, 200));
    SelectObject(mem, old);
}

static void rs_paint_controls(HDC mem, int W, int H, HFONT fbig, HFONT fnorm, HFONT fsmall)
{
    RECT bar = { 0, H / 20, W, H / 20 + H / 9 }, tx, hd;
    HBRUSH br;
    int i, rowh, y0, xk, xp, xr = W - W / 12, xl = W / 12;
    char buf[160];

    br = CreateSolidBrush(RGB(139, 22, 20));
    rs_fill(mem, &bar, br);
    DeleteObject(br);
    tx.left = xl; tx.right = W; tx.top = bar.top; tx.bottom = bar.bottom;
    SelectObject(mem, fbig);
    rs_text(mem, "CONTROLS", &tx, DT_LEFT | DT_VCENTER, RGB(240, 232, 215));
    rs_paint_restart(mem, W, H, fsmall);

    xk = xl + (xr - xl) * 36 / 100;
    xp = xl + (xr - xl) * 69 / 100;
    y0 = H * 33 / 100;
    rowh = H * 56 / 100 / RS_VIS;
    SelectObject(mem, fsmall);
    hd.top = y0 - rowh * 7 / 10; hd.bottom = y0; hd.left = xk; hd.right = xp - 10;
    rs_text(mem, "KEYBOARD AND MOUSE", &hd, DT_LEFT | DT_VCENTER, RGB(200, 120, 90));
    hd.left = xp; hd.right = xr;
    rs_text(mem, "GAMEPAD", &hd, DT_LEFT | DT_VCENTER, RGB(200, 120, 90));

    memset(s_crow_rc, 0, sizeof s_crow_rc);
    memset(s_ckey_rc, 0, sizeof s_ckey_rc);
    memset(s_cpad_rc, 0, sizeof s_cpad_rc);
    for (i = s_ctop; i < CT_ROWS && i < s_ctop + RS_VIS; i++) {
        RECT row = { xl, y0 + (i - s_ctop) * rowh, xr, y0 + (i - s_ctop + 1) * rowh - 3 };
        RECT lab = row, kc = row, pc = row;
        int sel = i == s_csel;
        s_crow_rc[i] = row;
        lab.left += 22; lab.right = xk - 8;
        kc.left = xk; kc.right = xp - 12;
        pc.left = xp; pc.right = xr;
        s_ckey_rc[i] = kc;
        s_cpad_rc[i] = pc;
        if (sel) {
            RECT stripe = { row.left, row.top, row.left + 6, row.bottom };
            br = CreateSolidBrush(RGB(60, 20, 18));
            rs_fill(mem, &row, br);
            DeleteObject(br);
            br = CreateSolidBrush(RGB(200, 40, 34));
            rs_fill(mem, &stripe, br);
            DeleteObject(br);
            {   /* the chosen cell */
                RECT cell = s_ccol == 0 ? kc : pc;
                RECT fr = cell;
                br = CreateSolidBrush(RGB(110, 36, 30));
                rs_fill(mem, &fr, br);
                DeleteObject(br);
            }
        }
        SelectObject(mem, fnorm);
        rs_text(mem, ct_label(i), &lab, DT_LEFT | DT_VCENTER, sel ? RGB(255, 245, 225) : RGB(205, 200, 188));
        if (i == CT_ROWS - 1)
            continue;
        ct_key_text(i, buf, sizeof buf);
        if (sel && s_cap == 1 && s_ccol == 0) {
            snprintf(buf, sizeof buf, "Press a key or mouse button...");
            rs_text(mem, buf, &kc, DT_LEFT | DT_VCENTER, RGB(235, 180, 70));
        } else {
            kc.left += 10;
            rs_text(mem, buf, &kc, DT_LEFT | DT_VCENTER, sel && s_ccol == 0 ? RGB(255, 245, 225) : RGB(215, 210, 196));
        }
        ct_pad_text(i, buf, sizeof buf);
        if (sel && s_cap == 2 && s_ccol == 1) {
            snprintf(buf, sizeof buf, "Press a gamepad button...");
            rs_text(mem, buf, &pc, DT_LEFT | DT_VCENTER, RGB(235, 180, 70));
        } else {
            pc.left += 10;
            rs_text(mem, buf, &pc, DT_LEFT | DT_VCENTER, sel && s_ccol == 1 ? RGB(255, 245, 225) : RGB(215, 210, 196));
        }
    }
    rs_scrollbar(mem, xr + 12, y0, RS_VIS * rowh - 3, CT_ROWS, s_ctop, RS_VIS);
    {
        RECT ft = { xl, H * 92 / 100, xr, H };
        SelectObject(mem, fsmall);
        s_back_rc.left = xr - W / 7; s_back_rc.right = xr;
        s_back_rc.top = ft.top - 6; s_back_rc.bottom = H * 98 / 100;
        rs_text(mem, s_cap ? "Esc: cancel      Delete: clear"
                           : "Enter / click: change    Insert: add another    Delete: clear    Left / Right: keyboard or gamepad",
                &ft, DT_LEFT | DT_TOP, RGB(150, 146, 134));
        rs_text(mem, "[ Back ]", &s_back_rc, DT_RIGHT | DT_TOP, RGB(225, 100, 80));
        if (s_ctop > 0) {
            RECT up = { xl, y0 - rowh * 7 / 10, xr, y0 };
            rs_text(mem, "^ more above", &up, DT_RIGHT | DT_VCENTER, RGB(150, 146, 134));
        }
        if (s_ctop + RS_VIS < CT_ROWS) {
            RECT dn = { xl, y0 + RS_VIS * rowh, xr, y0 + RS_VIS * rowh + rowh * 2 / 3 };
            rs_text(mem, "v more below", &dn, DT_RIGHT | DT_VCENTER, RGB(150, 146, 134));
        }
    }
}

static void rs_paint(HWND hw)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hw, &ps), mem;
    HBITMAP bmp, old;
    RECT cl;
    int W, H, i, rowh, y0, fh, nrows, pvis;
    HFONT fbig, fnorm, fsmall, fo;
    HBRUSH br;
    char buf[64];

    GetClientRect(hw, &cl);
    W = cl.right;
    H = cl.bottom;
    s_curW = W;
    mem = CreateCompatibleDC(dc);
    bmp = CreateCompatibleBitmap(dc, W, H);
    old = (HBITMAP)SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);

    br = CreateSolidBrush(RGB(16, 16, 15));
    rs_fill(mem, &cl, br);
    DeleteObject(br);

    fh = H / 26;
    fbig = rs_font(H / 13, FW_BOLD);
    fnorm = rs_font(fh, FW_SEMIBOLD);
    fsmall = rs_font(fh * 2 / 3, FW_NORMAL);
    fo = (HFONT)SelectObject(mem, fnorm);

    if (s_page == 2) {
        hued_paint(mem, W, H, fnorm, fsmall);
        goto paint_done;
    }
    if (s_page == 1) {
        rs_paint_controls(mem, W, H, fbig, fnorm, fsmall);
        goto paint_done;
    }
    {   /* the red title band, like the game's menus */
        RECT bar = { 0, H / 20, W, H / 20 + H / 9 };
        RECT tx;
        br = CreateSolidBrush(RGB(139, 22, 20));
        rs_fill(mem, &bar, br);
        DeleteObject(br);
        tx.left = W / 12; tx.right = W; tx.top = bar.top; tx.bottom = bar.bottom;
        SelectObject(mem, fbig);
        char ttl[160];
        const char *title = s_cat < 0 ? (s_grp < 0 ? "RECOMP SETTINGS" : k_grp_def[s_grp].name) : k_cat_def[s_cat].name;
        if (s_cat >= 0 && s_cat < RS_NCAT) {     /* "Effects > Blood": the group in front of a leaf of a group with several */
            int g = rs_grp_of_leaf(s_cat);
            if (g >= 0 && k_grp_def[g].n > 1) {
                snprintf(ttl, sizeof ttl, "%s > %s", rs_tr(k_grp_def[g].name), rs_tr(k_cat_def[s_cat].name));
                title = ttl;
            }
        }
        if (s_cat == RS_SEARCH && s_rtl) title = "نتائج البحث";
        rs_text(mem, s_reconnect_menu ? "DISCONNECTED" : netplay_active && s_cat < 0 && s_grp < 0 ? "ONLINE MATCH" : title, &tx, DT_LEFT | DT_VCENTER, RGB(240, 232, 215));
        if (netplay_active && s_cat<0) {
            RECT info={ W/12,bar.bottom,W,H*27/100 };
            SelectObject(mem,fsmall);
            rs_text(mem,s_reconnect_menu ? "Reconnect to the current round while the host is playing." : netplay_player==1 ?
                "Esc   Resume      Tab   Deaths and ping      F7   Vote      F8   Rematch      F9   Change map" :
                "Esc   Resume      Tab   Deaths and ping      F7   Vote rematch",
                &info,DT_LEFT|DT_VCENTER,RGB(225,210,180));
        } else rs_paint_restart(mem, W, H, fsmall);
        if (s_win_mode) {                          /* how the window is handled */
            RECT hn = bar;
            hn.top = bar.bottom - H / 22; hn.right = W - W / 40;
            SelectObject(mem, fsmall);
            rs_text(mem, "drag this bar to move, drag the edges to resize", &hn, DT_RIGHT | DT_VCENTER, RGB(225, 170, 150));
        }
    }

    {
        char label[1024], q[192];
        SetRect(&s_find_box, W / 12, H * 18 / 100, W * 3 / 4, H * 26 / 100);
        FillRect(mem, &s_find_box, (HBRUSH)GetStockObject(BLACK_BRUSH));
        SelectObject(mem, fsmall);
        WideCharToMultiByte(CP_UTF8, 0, s_query, -1, q, sizeof q, NULL, NULL);
        const char *hint = s_rtl ? "بحث" : "Search";
        if (!*s_query)
            snprintf(label, sizeof label, "  %s   %s", hint, s_finding ? "|" : "(Ctrl+F)");
        else
            snprintf(label, sizeof label, "  %s %s", q, s_finding ? "|" : "");
        rs_text(mem, label, &s_find_box, DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS, s_finding ? RGB(255,200,90) : RGB(220,215,200));
    }
    y0 = H * 28 / 100;
    rowh = H * 62 / 100 / RS_VIS;
    memset(s_row_rc, 0, sizeof s_row_rc);
    memset(s_sl_rc, 0, sizeof s_sl_rc);
    memset(s_def_rc, 0, sizeof s_def_rc);
    nrows = rs_n();
    if (s_sel >= nrows) s_sel = nrows ? nrows - 1 : 0;
    if (!nrows && s_cat == RS_SEARCH) {
        RECT empty = { W / 12, y0, W - W / 12, y0 + rowh };
        SelectObject(mem, fnorm);
        rs_text(mem, s_rtl ? "لا توجد نتائج" : "No results", &empty, DT_CENTER | DT_VCENTER, RGB(220,215,200));
    }
    pvis = rs_vis();
    if (s_sel >= s_top + pvis)               /* the list shrank to make room for a preview: keep the cursor in view */
        s_top = s_sel - pvis + 1;
    if (s_top > 0 && s_top > nrows - pvis)
        s_top = nrows > pvis ? nrows - pvis : 0;
    for (i = s_top; i < nrows && i < s_top + pvis; i++) {
        RECT row = { W / 12, y0 + (i - s_top) * rowh, W - W / 12, y0 + (i - s_top + 1) * rowh - 4 };
        RECT lab, val, tag;
        const RsRow *R = s_cat < 0 ? &k_rows[s_apply_row] : rs_rowp(i);   /* the last entry of the list is Apply and restart */
        int is_cat = s_cat < 0 && (s_grp >= 0 || i < RS_NGRP);
        int leave = netplay_active && !is_cat && R->adj==a_apply;
        int pend = !leave && !is_cat && R->pending && R->pending();
        int off = !leave && !is_cat && R->enabled && !R->enabled();        /* greyed out: shown, not changeable */
        const RsSlider *sl;
        s_row_rc[i] = row;
        if (i == s_sel) {
            RECT stripe = { row.left, row.top, row.left + 6, row.bottom };
            br = CreateSolidBrush(RGB(70, 22, 20));
            rs_fill(mem, &row, br);
            DeleteObject(br);
            br = CreateSolidBrush(RGB(200, 40, 34));
            rs_fill(mem, &stripe, br);
            DeleteObject(br);
        }
        lab = row; lab.left += 24; lab.right = row.left + (row.right - row.left) * 40 / 100;
        val = row; val.left = row.left + (row.right - row.left) * 40 / 100; val.right = row.left + (row.right - row.left) * 72 / 100;
        tag = row; tag.left = val.right + 12;
        if (!is_cat && R->swatch) {   /* the colour square beside the value; dimmed while the row is greyed out */
            int sw_rgb[3], sz = (row.bottom - row.top) * 55 / 100;
            RECT sq, edge;
            R->swatch(sw_rgb);
            sq.left = val.right + 12; sq.right = sq.left + sz;
            sq.top = row.top + (row.bottom - row.top - sz) / 2; sq.bottom = sq.top + sz;
            edge = sq;
            InflateRect(&edge, 2, 2);                                  /* a light edge keeps dark colours visible */
            br = CreateSolidBrush(RGB(150, 146, 136));
            rs_fill(mem, &edge, br);
            DeleteObject(br);
            br = CreateSolidBrush(off ? RGB(sw_rgb[0] / 2, sw_rgb[1] / 2, sw_rgb[2] / 2) : RGB(sw_rgb[0], sw_rgb[1], sw_rgb[2]));
            rs_fill(mem, &sq, br);
            DeleteObject(br);
            tag.left = edge.right + 10;
        }
        if (!is_cat && R->thumb) {    /* a small picture of the chosen option beside the value */
            int th = (row.bottom - row.top) - 6;
            RECT bx;
            bx.left = val.right + 12; bx.right = bx.left + th * 2; bx.top = row.top + 3; bx.bottom = bx.top + th;
            R->thumb(mem, &bx, i == s_sel);
            tag.left = bx.right + 10;
        }
        SelectObject(mem, fnorm);
        if (is_cat) {                 /* the list of categories: a name, how many rows it holds, an arrow */
            RECT whole = row;
            whole.left += 24;
            if (s_reconnect_menu) {
                rs_text(mem, i ? "Return to main menu" : "Reconnect", &whole, DT_LEFT | DT_VCENTER,
                    i == s_sel ? RGB(255, 245, 225) : RGB(205, 200, 188));
                            buf[0]=0;
            } else if (s_grp >= 0) {
                int lf = k_grp_def[s_grp].leaf[i];
                rs_text(mem, k_cat_def[lf].name, &whole, DT_LEFT | DT_VCENTER,
                        i == s_sel ? RGB(255, 245, 225) : RGB(205, 200, 188));
                snprintf(buf, sizeof buf, "%d", s_cat_n[lf]);
            } else {
                int kk, tot = 0;
                for (kk = 0; kk < k_grp_def[i].n; kk++)
                    tot += s_cat_n[k_grp_def[i].leaf[kk]];
                rs_text(mem, k_grp_def[i].name, &whole, DT_LEFT | DT_VCENTER,
                        i == s_sel ? RGB(255, 245, 225) : RGB(205, 200, 188));
                snprintf(buf, sizeof buf, "%d", tot);
            }
            tag = row; tag.right -= 20;
            SelectObject(mem, fsmall);
            rs_text(mem, buf, &tag, DT_RIGHT | DT_VCENTER, RGB(120, 118, 108));
            SelectObject(mem, fnorm);
            continue;
        }
        rs_text(mem, leave ? "Leave server" : R->name, &lab, DT_LEFT | DT_VCENTER,
                off ? RGB(105, 103, 96) : i == s_sel ? RGB(255, 245, 225) : RGB(205, 200, 188));
        if (leave) strcpy_s(buf,sizeof buf,"Press A / Enter"); else R->text(buf, sizeof buf);
        sl = rs_slider_of(R);
        if (sl) {   /* the slider takes the left of the value cell, the value stays at its right */
            int tw = (val.right - val.left) * 34 / 100, cy = (row.top + row.bottom) / 2, hh = (row.bottom - row.top) * 26 / 100;
            int n = sl->n > 1 ? sl->n : 2, p = rs_clampi(sl->pos(), n), hx;
            RECT tk, fl, hd, vt = val;
            tk.left = val.left + 12; tk.right = val.right - tw; tk.top = cy - 2; tk.bottom = cy + 2;
            s_sl_rc[i] = tk;
            hx = tk.left + (tk.right - tk.left) * p / (n - 1);
            fl = tk; fl.right = hx;
            hd.left = hx - 4; hd.right = hx + 4; hd.top = cy - hh; hd.bottom = cy + hh;
            br = CreateSolidBrush(off ? RGB(50, 48, 45) : RGB(70, 66, 62));
            rs_fill(mem, &tk, br);
            DeleteObject(br);
            br = CreateSolidBrush(off ? RGB(90, 60, 56) : RGB(200, 40, 34));
            rs_fill(mem, &fl, br);
            DeleteObject(br);
            br = CreateSolidBrush(off ? RGB(120, 118, 110) : s_sl_drag == i ? RGB(255, 140, 110) : i == s_sel ? RGB(255, 245, 225) : RGB(190, 185, 172));
            rs_fill(mem, &hd, br);
            DeleteObject(br);
            vt.left = tk.right + 6;
            rs_text(mem, buf, &vt, DT_CENTER | DT_VCENTER,
                    off ? RGB(105, 103, 96) : i == s_sel ? RGB(255, 245, 225) : RGB(225, 220, 205));
        } else {
            rs_text(mem, buf, &val, DT_CENTER | DT_VCENTER,
                    off ? RGB(105, 103, 96) : i == s_sel ? RGB(255, 245, 225) : RGB(225, 220, 205));
        }
        if (i == s_sel && !off && !sl && R->adj != a_apply) {
            RECT l = val, r = val;
            rs_text(mem, s_rtl ? ">" : "<", &l, DT_LEFT | DT_VCENTER, RGB(230, 90, 70));   /* mirrored: the left cell is drawn on the right */
            rs_text(mem, s_rtl ? "<" : ">", &r, DT_RIGHT | DT_VCENTER, RGB(230, 90, 70));
        }
        SelectObject(mem, fsmall);
        if (R->reset) {   /* [ Default ]: at the far end of the row, dimmed while the value already is the default */
            RECT bt = row;
            int is_def = R->is_def && R->is_def();
            bt.right = row.right - 8; bt.left = bt.right - (row.right - row.left) * 14 / 100;
            bt.top = row.top + 4; bt.bottom = row.bottom - 4;
            s_def_rc[i] = bt;
            br = CreateSolidBrush(is_def ? RGB(30, 29, 27) : RGB(80, 30, 27));
            rs_fill(mem, &bt, br);
            DeleteObject(br);
            rs_text(mem, "Default", &bt, DT_CENTER | DT_VCENTER, is_def ? RGB(105, 103, 96) : RGB(235, 120, 98));
            tag.right = bt.left - 6;
        }
        rs_text(mem, leave ? "Disconnect" : off && R->off ? R->off : pend && R->adj != a_apply ? (R->adj == a_ramount ? "next level load" : "restart to apply") : R->tag, &tag, DT_LEFT | DT_VCENTER,
                pend && !off ? RGB(230, 175, 60) : RGB(120, 118, 108));
    }

    if (rs_screenfx_open()) {
        const char *nm = rs_rowp(s_sel)->name;
        RECT av;
        av.left = W / 12; av.right = W - W / 12;
        av.top = y0 + pvis * rowh + 8; av.bottom = H * 91 / 100;
        if (g_gpu_filter > 0 && (!strcmp(nm, "Screen filter") || !strcmp(nm, "Filter strength"))) {
            RECT filter = av;
            av.right = W / 2 - 4;
            filter.left = W / 2 + 4;
            fprev_paint(mem, &filter, g_gpu_filter, g_gpu_filter_str);
        }
        if (recomp_screenfx_rain_style_get()) lprev_paint(mem, &av);   /* the rain preview only while Screen rain style is Water lens */
    }
    if (rs_sqm_preview()) {
        RECT av;
        av.left = W / 6; av.right = W - W / 6;
        av.top = y0 + pvis * rowh + 8; av.bottom = H * 91 / 100;
        sqm_preview(mem, &av);
    }
    rs_scrollbar(mem, W - W / 12 + 12, y0, pvis * rowh - 4, nrows, s_top, pvis);
    {   /* footer */
        RECT ft = { W / 12, H * 92 / 100, W - W / 12, H };
        SelectObject(mem, fsmall);
        s_back_rc.left = W - W / 12 - W / 7; s_back_rc.right = W - W / 12;
        s_back_rc.top = ft.top - 6; s_back_rc.bottom = H * 98 / 100;
        rs_text(mem, s_cat < 0 && s_grp < 0 ? "Up / Down / wheel  select      Enter / click  open      B / Esc  close"
                   : s_cat < 0 ? "Up / Down / wheel  select      Enter / click  open      B / Esc  back"
                               : "Up / Down / wheel  select      Left / Right  change      B / Esc  back", &ft,
                DT_LEFT | DT_TOP, RGB(150, 146, 134));
        rs_text(mem, "[ Back ]", &s_back_rc, DT_RIGHT | DT_TOP, RGB(225, 100, 80));
        if (s_top > 0) {
            RECT up = { W / 12, y0 - rowh * 2 / 3, W - W / 12, y0 };
            rs_text(mem, "^ more above", &up, DT_RIGHT | DT_VCENTER, RGB(150, 146, 134));
        }
        if (s_top + pvis < nrows) {
            RECT dn = { W / 12, y0 + pvis * rowh - 2, W - W / 12, y0 + pvis * rowh + rowh * 2 / 3 };
            rs_text(mem, "v more below", &dn, DT_RIGHT | DT_VCENTER, RGB(150, 146, 134));
        }
    }

paint_done:
    SelectObject(mem, fo);
    DeleteObject(fbig);
    DeleteObject(fnorm);
    DeleteObject(fsmall);
    BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hw, &ps);
}

/* the pad, read here (the game's copy is held at rest while this is up) */
typedef struct { WORD wButtons; BYTE lt, rt; SHORT lx, ly, rx, ry; } RsPad;
typedef struct { DWORD packet; RsPad pad; } RsXState;
typedef DWORD (WINAPI *RsXGet)(DWORD, RsXState *);

/* the physical buttons as bits 0..15 in the order the bindings count them */
static unsigned rs_pad_mask(const RsXState *st)
{
    static const struct { WORD bit; int pb; } m[] = {
        { 0x1000, 0 }, { 0x2000, 1 }, { 0x4000, 2 }, { 0x8000, 3 }, { 0x0100, 4 }, { 0x0200, 5 },
        { 0x0040, 8 }, { 0x0080, 9 }, { 0x0010, 10 }, { 0x0020, 11 },
        { 0x0001, 12 }, { 0x0002, 13 }, { 0x0004, 14 }, { 0x0008, 15 },
    };
    unsigned r = 0;
    int i;
    for (i = 0; i < (int)(sizeof m / sizeof m[0]); i++)
        if (st->pad.wButtons & m[i].bit)
            r |= 1u << m[i].pb;
    if (st->pad.lt > 100) r |= 1u << 6;
    if (st->pad.rt > 100) r |= 1u << 7;
    return r;
}

static void rs_pad_tick(void)
{
    static RsXGet get;
    static int tried;
    static DWORD held_dir, held_since, last_rep;
    static unsigned prev_mask;
    RsXState st;
    DWORD dir = 0, now = GetTickCount();
    unsigned mask, rising;
    WORD b;

    if (!tried) {
        HMODULE m = LoadLibraryExA("xinput1_4.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        tried = 1;
        if (m)
            get = (RsXGet)GetProcAddress(m, "XInputGetState");
    }
    if (!get || get(0, &st) != ERROR_SUCCESS)
        return;
    b = st.pad.wButtons;
    mask = rs_pad_mask(&st);
    rising = mask & ~prev_mask;
    prev_mask = mask;
    if (s_cap == 2) {                                   /* waiting for a button */
        int pb;
        if (now - s_cap_tick > 10000u) {
            s_cap = 0;
            InvalidateRect(s_hwnd, NULL, FALSE);
        } else if (now - s_cap_tick > 250u && rising) {
            for (pb = 0; pb < 16; pb++)
                if (rising >> pb & 1)
                    break;
            ct_assign_pad(pb);
        }
        return;
    }
    if ((b & 0x0001) || st.pad.ly > 16000) dir = 1;        /* up */
    else if ((b & 0x0002) || st.pad.ly < -16000) dir = 2;  /* down */
    else if ((b & 0x0004) || st.pad.lx < -16000) dir = 3;  /* left */
    else if ((b & 0x0008) || st.pad.lx > 16000) dir = 4;   /* right */
    if (dir && (dir != held_dir || (now - held_since > 380 && now - last_rep > 90))) {
        if (dir != held_dir)
            held_since = now;
        held_dir = dir;
        last_rep = now;
        rs_nav((int)dir);
    } else if (!dir) {
        held_dir = 0;
    }
    if (rising & 1u)                                        /* A */
        rs_activate();
    if (rising & 2u)                                        /* B */
        rs_back();
}

/* a window message's key as the binding code (the left / right Shift, Ctrl, Alt apart) */
static unsigned rs_vk_code(WPARAM wp, LPARAM lp)
{
    UINT sc = (UINT)((lp >> 16) & 0xFF);
    int ext = (int)((lp >> 24) & 1);
    if (wp == VK_SHIFT)
        return MapVirtualKeyA(sc, MAPVK_VSC_TO_VK_EX);
    if (wp == VK_CONTROL)
        return ext ? VK_RCONTROL : VK_LCONTROL;
    if (wp == VK_MENU)
        return ext ? VK_RMENU : VK_LMENU;
    return (unsigned)wp;
}

static void rs_hover_cell(POINT p)
{
    int i;
    if (s_page == 0) {
        for (i = 0; i < RS_ROWS; i++)
            if (PtInRect(&s_row_rc[i], p) && s_sel != i) {
                s_sel = i;
                InvalidateRect(s_hwnd, NULL, FALSE);
            }
    } else if (!s_cap) {
        for (i = 0; i < CT_ROWS; i++)
            if (PtInRect(&s_crow_rc[i], p)) {
                int col = p.x >= s_cpad_rc[i].left ? 1 : 0;
                if (s_csel != i || s_ccol != col) {
                    s_csel = i;
                    s_ccol = col;
                    InvalidateRect(s_hwnd, NULL, FALSE);
                }
            }
    }
}

static void rs_target(int gx, int gy, int gw, int gh, RECT *r)
{
    int ww = s_win_mode ? gw * 62 / 100 : gw, wh = s_win_mode ? gh * 78 / 100 : gh;

    if (s_win_mode && s_win_user) {                 /* where the player left it */
        r->left = gx + (int)((long long)gw * s_win_fx / 10000);
        r->top = gy + (int)((long long)gh * s_win_fy / 10000);
        r->right = r->left + (int)((long long)gw * s_win_fw / 10000);
        r->bottom = r->top + (int)((long long)gh * s_win_fh / 10000);
        return;
    }
    r->left = gx + (gw - ww) / 2;
    r->top = gy + (gh - wh) / 2;
    r->right = r->left + ww;
    r->bottom = r->top + wh;
}

/* ---- F1 window: move by the red bar, resize by the edges ---------------------------
 * Done by hand (capture + SetWindowPos) so the popup needs no system frame. The place is kept as fractions of the
 * game picture (menu_rect in the ini), so it survives a change of resolution or window size. */
#define RS_EDGE 8
static int   s_wdrag;                /* 0 none; else the grabbed parts: 1 left, 2 right, 4 top, 8 bottom, 16 the bar (move) */
static POINT s_wd_c;                 /* the cursor when the grab started */
static RECT  s_wd_r;                 /* the window then */

static void rs_game_rect(RECT *g)
{
    HWND game = FindWindowA("XboxRecompFramebuffer", NULL);
    RECT cl;
    POINT tl = { 0, 0 };
    if (game) {
        GetClientRect(game, &cl);
        ClientToScreen(game, &tl);
        g->left = tl.x; g->top = tl.y; g->right = tl.x + cl.right; g->bottom = tl.y + cl.bottom;
    } else {
        g->left = 0; g->top = 0; g->right = GetSystemMetrics(SM_CXSCREEN); g->bottom = GetSystemMetrics(SM_CYSCREEN);
    }
}

static int rs_win_hit(HWND hw, int x, int y)
{
    RECT cl;
    int m = 0;
    if (!s_win_mode)
        return 0;
    GetClientRect(hw, &cl);
    if (x < RS_EDGE) m |= 1;
    if (x >= cl.right - RS_EDGE) m |= 2;
    if (y < RS_EDGE) m |= 4;
    if (y >= cl.bottom - RS_EDGE) m |= 8;
    if (!m && s_page == 0 && y >= cl.bottom / 20 && y < cl.bottom / 20 + cl.bottom / 9)
        m = 16;
    if (!m && s_page == 2 && y < hued_band_bottom())        /* the HUD editor's red title band moves the window too */
        m = 16;
    return m;
}

static void rs_win_drag(HWND hw)
{
    POINT c;
    RECT r = s_wd_r, g;
    int dx, dy, gw, gh, minw, minh;

    GetCursorPos(&c);
    rs_game_rect(&g);
    gw = g.right - g.left;
    gh = g.bottom - g.top;
    if (gw < 1 || gh < 1)
        return;
    dx = c.x - s_wd_c.x;
    dy = c.y - s_wd_c.y;
    minw = gw * 20 / 100;
    minh = gh * 30 / 100;
    if (s_wdrag == 16) {
        OffsetRect(&r, dx, dy);
        if (r.left < g.left) OffsetRect(&r, g.left - r.left, 0);
        if (r.right > g.right) OffsetRect(&r, g.right - r.right, 0);
        if (r.top < g.top) OffsetRect(&r, 0, g.top - r.top);
        if (r.bottom > g.bottom) OffsetRect(&r, 0, g.bottom - r.bottom);
    } else {
        if (s_wdrag & 1) { r.left += dx; if (r.left < g.left) r.left = g.left; if (r.right - r.left < minw) r.left = r.right - minw; }
        if (s_wdrag & 2) { r.right += dx; if (r.right > g.right) r.right = g.right; if (r.right - r.left < minw) r.right = r.left + minw; }
        if (s_wdrag & 4) { r.top += dy; if (r.top < g.top) r.top = g.top; if (r.bottom - r.top < minh) r.top = r.bottom - minh; }
        if (s_wdrag & 8) { r.bottom += dy; if (r.bottom > g.bottom) r.bottom = g.bottom; if (r.bottom - r.top < minh) r.bottom = r.top + minh; }
    }
    SetWindowPos(hw, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_NOZORDER);
    s_win_fx = (int)((long long)(r.left - g.left) * 10000 / gw);
    s_win_fy = (int)((long long)(r.top - g.top) * 10000 / gh);
    s_win_fw = (int)((long long)(r.right - r.left) * 10000 / gw);
    s_win_fh = (int)((long long)(r.bottom - r.top) * 10000 / gh);
    s_win_user = 1;
    InvalidateRect(hw, NULL, FALSE);
}

static LPCSTR rs_win_cursor(int m)
{
    if (m == 16) return IDC_SIZEALL;
    if (m == 3 || m == 1 || m == 2) return IDC_SIZEWE;
    if (m == 4 || m == 8 || m == 12) return IDC_SIZENS;
    if (m == 5 || m == 10) return IDC_SIZENWSE;
    if (m == 6 || m == 9) return IDC_SIZENESW;
    return IDC_ARROW;
}

/* The overlay is a separate top-most window, so it has to follow the game's: hidden while the game is minimised
 * or another program is in front (Alt+Tab, F9 then another window ...), shown again when the game is back, and
 * moved/resized with the game's client area (F11 window <-> fullscreen, dragging the window).
 * Returns 1 while it is shown. */
static int rs_follow(HWND hw)
{
    static HWND game;
    DWORD pid = 0;
    HWND fg;
    RECT cl, cur, want;
    POINT tl = { 0, 0 };
    int show, vis = IsWindowVisible(hw);

    if (!game || !IsWindow(game))
        game = FindWindowA("XboxRecompFramebuffer", NULL);
    if (!game)
        return 1;
    fg = GetForegroundWindow();
    if (fg)
        GetWindowThreadProcessId(fg, &pid);
    show = IsWindowVisible(game) && !IsIconic(game) && pid == GetCurrentProcessId();
    if (!show) {
        if (vis)
            ShowWindow(hw, SW_HIDE);
        if (s_catch)
            ShowWindow(s_catch, SW_HIDE);
        return 0;
    }
    GetClientRect(game, &cl);
    ClientToScreen(game, &tl);
    rs_target(tl.x, tl.y, cl.right, cl.bottom, &want);
    GetWindowRect(hw, &cur);
    if (!s_wdrag && (cur.left != want.left || cur.top != want.top || cur.right != want.right || cur.bottom != want.bottom)) {
        SetWindowPos(hw, HWND_TOPMOST, want.left, want.top, want.right - want.left, want.bottom - want.top, SWP_NOACTIVATE);
        InvalidateRect(hw, NULL, FALSE);
    }
    if (s_catch) {
        GetWindowRect(s_catch, &cur);
        if (cur.left != tl.x || cur.top != tl.y || cur.right - cur.left != cl.right || cur.bottom - cur.top != cl.bottom)
            SetWindowPos(s_catch, hw, tl.x, tl.y, cl.right, cl.bottom, SWP_NOACTIVATE);
    }
    if (!vis) {
        if (s_catch)
            ShowWindow(s_catch, SW_SHOWNA);
        ShowWindow(hw, SW_SHOWNA);
        SetForegroundWindow(hw);
        SetFocus(hw);
    }
    return 1;
}

static LRESULT CALLBACK rs_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT:
        rs_paint(hw);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (s_rst_arm && GetTickCount() - s_rst_arm >= 3000u) {      /* the restart button was not confirmed */
            s_rst_arm = 0;
            InvalidateRect(hw, NULL, FALSE);
        }
        if (rs_screenfx_open()) {   /* only the preview animation needs periodic refresh */
            static DWORD last_rp;
            DWORD tn = GetTickCount();
            if (tn - last_rp >= 50u) {
                last_rp = tn;
                InvalidateRect(hw, NULL, FALSE);
            }
        }
        if (rs_follow(hw))
            rs_pad_tick();
        return 0;
    case WM_SYSKEYDOWN:
    case WM_KEYDOWN: {
        unsigned code = rs_vk_code(wp, lp);
        if (!s_page && !s_cap && msg == WM_KEYDOWN && wp != VK_F1) {
            if (wp == 'F' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                s_finding = 1;
                *s_query = 0;
                rs_find();
                InvalidateRect(hw, NULL, FALSE);
                return 0;
            }
            if (s_finding) {
                int n = lstrlenW(s_query);
                if (wp == VK_ESCAPE) rs_back();
                else if (wp == VK_RETURN) s_finding = 0;
                else if (wp == VK_UP || wp == VK_DOWN) rs_select(wp == VK_UP ? -1 : 1);
                else {
                    BYTE keys[256];
                    WCHAR ch[8];
                    if (wp == VK_BACK && n) s_query[n-1] = 0;
                    else if (n < 47 && GetKeyboardState(keys) &&
                        ToUnicode((UINT)wp, (lp >> 16) & 255, keys, ch, 8, 0) == 1 && ch[0] >= 32) {
                        s_query[n] = ch[0];
                        s_query[n+1] = 0;
                    }
                    rs_find();
                }
                InvalidateRect(hw, NULL, FALSE);
                return 0;
            }
        }
        if (s_cap == 1) {
            if (lp & (1 << 30))                         /* the repeat of the key that started it */
                return 0;
            if (code == VK_ESCAPE)
                rs_back();
            else if (code == VK_DELETE)
                ct_clear();
            else
                ct_assign_key(code);
            return 0;
        }
        if (msg == WM_SYSKEYDOWN)
            break;
        if (s_page == 2 && wp != VK_F1 && wp != VK_ESCAPE && wp != VK_BACK) {
            int r = hued_key(wp);
            if (r == 2)
                rs_save();
            if (r)
                InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        switch (wp) {
        case VK_UP: case 'W': rs_nav(1); break;
        case VK_DOWN: case 'S': rs_nav(2); break;
        case VK_LEFT: case 'A': rs_nav(3); break;
        case VK_RIGHT: case 'D': rs_nav(4); break;
        case VK_RETURN: case VK_SPACE: rs_activate(); break;
        case VK_ESCAPE: case VK_BACK: rs_back(); break;
        case VK_F1: PostMessage(hw, WM_CLOSE, 0, 0); break;      /* F1 again closes the panel at once, from any page */
        case VK_INSERT: if (s_page == 1 && !s_cap) ct_begin(1); break;
        case VK_DELETE: if (s_page == 1 && !s_cap) ct_clear(); break;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (s_page == 2 && s_wdrag) {                    /* moving or sizing the window over the HUD editor */
            rs_win_drag(hw);
            return 0;
        }
        if (s_page == 2) {
            hued_mouse(hw, 1, (short)LOWORD(lp), (short)HIWORD(lp), 0);
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        POINT p = { s_rtl ? s_curW - 1 - (short)LOWORD(lp) : (short)LOWORD(lp), (short)HIWORD(lp) };
        if (s_wdrag) {
            rs_win_drag(hw);
            return 0;
        }
        if (s_drag) {
            rs_drag_to(p.y);
            return 0;
        }
        if (s_sl_drag >= 0) {
            rs_slider_drag(s_sl_drag, p.x);
            return 0;
        }
        rs_hover_cell(p);
        return 0;
    }
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (s_page == 2 && s_wdrag) {
            s_wdrag = 0;
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
            rs_save();
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        if (s_page == 2) {
            if (msg == WM_LBUTTONUP && hued_mouse(hw, 2, (short)LOWORD(lp), (short)HIWORD(lp), 0) == 2)
                rs_save();
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        if (s_wdrag) {
            s_wdrag = 0;
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
            rs_save();                                   /* the new place and size go to the ini */
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        if (s_drag) {
            s_drag = 0;
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
            InvalidateRect(hw, NULL, FALSE);
        }
        if (s_sl_drag >= 0) {
            s_sl_drag = -1;
            if (msg == WM_LBUTTONUP)
                ReleaseCapture();
            rs_save();                                   /* the value of the slider goes to the ini */
            InvalidateRect(hw, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN: {
        if (s_page == 2 && msg == WM_LBUTTONDOWN) {      /* the red band and the edges first: move / size the window */
            int hit = rs_win_hit(hw, (short)LOWORD(lp), (short)HIWORD(lp));
            if (hit) {
                s_wdrag = hit;
                GetCursorPos(&s_wd_c);
                GetWindowRect(hw, &s_wd_r);
                SetCapture(hw);
                return 0;
            }
        }
        if (s_page == 2 && (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN)) {
            int r =hued_mouse(hw, msg == WM_LBUTTONDOWN ? 0 : 3, (short)LOWORD(lp), (short)HIWORD(lp), 0);
            if (r == 2)
                rs_save();
            if (r) {
                InvalidateRect(hw, NULL, FALSE);
                return 0;
            }
        }
        POINT p = { s_rtl ? s_curW - 1 - (short)LOWORD(lp) : (short)LOWORD(lp), (short)HIWORD(lp) };
        int i, btn = msg == WM_LBUTTONDOWN ? 0 : msg == WM_RBUTTONDOWN ? 1 : msg == WM_MBUTTONDOWN ? 2
                   : HIWORD(wp) == XBUTTON1 ? 3 : 4;
        if (s_cap == 1) {
            ct_assign_key(RS_MOUSE1 + (unsigned)btn);
            return msg == WM_XBUTTONDOWN ? TRUE : 0;
        }
        if (msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN)
            return msg == WM_XBUTTONDOWN ? TRUE : 0;
        if (!s_page && !s_cap && msg == WM_LBUTTONDOWN && PtInRect(&s_find_box, p)) {
            s_finding = 1;
            rs_find();
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        s_finding = 0;
        if (msg == WM_LBUTTONDOWN && !s_cap && PtInRect(&s_rst_rc, p)) {     /* [ Restart game ]: two clicks */
            if (s_rst_arm && GetTickCount() - s_rst_arm < 3000u) {
                rs_save();
                rs_restart_game();
            }
            s_rst_arm = GetTickCount();
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        if (msg == WM_LBUTTONDOWN && !s_cap) {          /* the red bar moves the window, its edges resize it */
            int hit = rs_win_hit(hw, (short)LOWORD(lp), (short)HIWORD(lp));
            if (hit) {
                s_wdrag = hit;
                GetCursorPos(&s_wd_c);
                GetWindowRect(hw, &s_wd_r);
                SetCapture(hw);
                return 0;
            }
        }
        if (msg == WM_LBUTTONDOWN && !s_cap && s_trk_on && PtInRect(&s_trk_hit, p)) {
            s_drag = 1;
            SetCapture(hw);
            rs_drag_to(p.y);
            return 0;
        }
        if (PtInRect(&s_back_rc, p) || (msg == WM_RBUTTONDOWN)) {
            rs_back();
            return 0;
        }
        if (s_page == 0 && s_cat >= 0 && msg == WM_LBUTTONDOWN) {   /* a [ Default ] button: the value goes back to the default */
            for (i = 0; i < RS_ROWS; i++)
                if (s_def_rc[i].right > s_def_rc[i].left && PtInRect(&s_def_rc[i], p)) {
                    const RsRow *R = rs_rowp(i);
                    s_sel = i;
                    if (R->reset)
                        R->reset();
                    rs_save();
                    InvalidateRect(hw, NULL, FALSE);
                    return 0;
                }
        }
        if (s_page == 0 && s_cat >= 0 && msg == WM_LBUTTONDOWN) {   /* a slider: grab the handle or jump to the clicked place */
            for (i = 0; i < RS_ROWS; i++)
                if (s_sl_rc[i].right > s_sl_rc[i].left && PtInRect(&s_row_rc[i], p) &&
                    p.x >= s_sl_rc[i].left - 12 && p.x <= s_sl_rc[i].right + 12) {
                    const RsRow *R = rs_rowp(i);
                    s_sel = i;
                    if (R->enabled && !R->enabled())
                        return 0;
                    s_sl_drag = i;
                    SetCapture(hw);
                    rs_slider_drag(i, p.x);
                    return 0;
                }
        }
        if (s_page == 0) {
            for (i = 0; i < RS_ROWS; i++)
                if (PtInRect(&s_row_rc[i], p)) {
                    int mid = s_row_rc[i].left + (s_row_rc[i].right - s_row_rc[i].left) * 56 / 100;
                    s_sel = i;
                    rs_change(p.x < mid ? -1 : 1);
                }
        } else {
            for (i = 0; i < CT_ROWS; i++)
                if (PtInRect(&s_crow_rc[i], p)) {
                    s_csel = i;
                    s_ccol = p.x >= s_cpad_rc[i].left ? 1 : 0;
                    ct_begin(0);
                }
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (s_page == 2) {
            if (hued_mouse(hw, 4, 0, 0, (short)HIWORD(wp)) == 2)
                rs_save();
            InvalidateRect(hw, NULL, FALSE);
            return 0;
        }
        if (s_cap == 1)
            ct_assign_key(RS_WHEEL);
        else
            rs_wheel((short)HIWORD(wp) > 0);      /* wheel up = the row above; values change with Left / Right or a click */
        return 0;
    case WM_SETCURSOR: {
        POINT c;
        int m = s_wdrag;
        if (!m && s_win_mode && !s_cap) {
            GetCursorPos(&c);
            ScreenToClient(hw, &c);
            m = rs_win_hit(hw, c.x, c.y);
        }
        SetCursor(LoadCursor(NULL, rs_win_cursor(m)));
        return TRUE;
    }
    case WM_CLOSE:
        InterlockedExchange(&s_quit, 1);
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hw, msg, wp, lp);
}

static LRESULT CALLBACK rs_catch_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp)
{
    if ((msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) && s_hwnd)
        PostMessage(s_hwnd, WM_CLOSE, 0, 0);
    return DefWindowProcA(hw, msg, wp, lp);
}

static DWORD WINAPI rs_thread(LPVOID unused)
{
    static int registered;
    HWND game = FindWindowA("XboxRecompFramebuffer", NULL);
    RECT rc = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    MSG m;
    (void)unused;

    if (game) {
        POINT tl = { 0, 0 };
        RECT cl;
        GetClientRect(game, &cl);
        ClientToScreen(game, &tl);
        rc.left = tl.x; rc.top = tl.y; rc.right = tl.x + cl.right; rc.bottom = tl.y + cl.bottom;
    }
    if (!registered) {
        WNDCLASSA wc;
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = rs_proc;
        wc.hInstance = GetModuleHandle(NULL);
        wc.lpszClassName = "RecompSettingsOverlay";
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = rs_catch_proc;
        wc.hInstance = GetModuleHandle(NULL);
        wc.lpszClassName = "RecompSettingsCatcher";
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        registered = 1;
    }
    s_sel = 0;
    s_top = 0;
    s_page = 0;
    s_cap = 0;
    s_cat = -1;
    s_grp = -1;
    s_finding = 0;
    *s_query = 0;
    s_rst_arm = 0;
    rs_build_cats();
    {
        RECT want;
        rs_target(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, &want);
        if (s_win_mode) {
            s_catch = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
                                      "RecompSettingsCatcher", "", WS_POPUP | WS_VISIBLE, rc.left, rc.top,
                                      rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, GetModuleHandle(NULL), NULL);
            if (s_catch)
                SetLayeredWindowAttributes(s_catch, 0, 1, LWA_ALPHA);
        }
        s_hwnd = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, "RecompSettingsOverlay", "Recomp Settings",
                                 WS_POPUP | WS_VISIBLE, want.left, want.top, want.right - want.left, want.bottom - want.top,
                                 NULL, NULL, GetModuleHandle(NULL), NULL);
    }
    if (s_hwnd) {
        SetForegroundWindow(s_hwnd);
        SetFocus(s_hwnd);
        SetTimer(s_hwnd, 1, 16, NULL);
        while (GetMessageA(&m, NULL, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
    }
    if (s_catch) {
        DestroyWindow(s_catch);
        s_catch = NULL;
    }
    s_hwnd = NULL;
    g_input_block = 0;
    mkb_release_all();
    if (s_inject_b)
        g_input_inject_b_until = GetTickCount() + 400;  /* the screen behind (Credits) backs out */
    if (game)
        SetForegroundWindow(game);
    s_closed_tick = GetTickCount();
    InterlockedExchange(&s_quit, 0);
    InterlockedExchange(&s_open, 0);
    rs_edit_sync();
    fprintf(stderr, "[SETTINGS] closed\n");
    return 0;
}

/* ---- the entries ---------------------------------------------------------------
 * 1. the Credits item of Options (front end); 2. F1, or the pad's Y button on a pause screen,
 * while any menu is up (hotkey thread below), so a player in a mission need not quit to the main menu. */

static void rs_open(int over_credits, int window, const char *why)
{
    /* The Credits hook can fire again while its screen reloads, so only that one waits 3 s after a close;
     * F1 and Y reopen at once (a key held through the close is not a new press, see the hotkey thread). */
    if (s_open || (over_credits && GetTickCount() - s_closed_tick <= 3000))
        return;
    s_reconnect_menu=netplay_disconnected();
    InterlockedExchange(&s_open, 1);
    s_inject_b = over_credits;
    s_win_mode = window;
    g_input_block = 1;
    fprintf(stderr, "[SETTINGS] opened (%s)\n", why);
    CloseHandle(CreateThread(NULL, 0, rs_thread, NULL, 0, NULL));
}

/* MENU ANIMATIONS and the screens that are not navigation (2026-12-23): the mission briefing (a soldier talks for 22 to 34 seconds), the
 * objectives, the results and medals, the end of the game, the credits. Their film runs on the menu's clock, so "Fast" and "Instant" rushed
 * it. While one of them is the open screen the menu clock keeps its own speed (game_patches.c, MENU ANIMATIONS); every other screen that
 * opens gives the speed back. Every screen opens its file each time it is shown (seen in three play logs). Not reset when a level opens:
 * the level loads while the soldier is still talking. */
volatile int g_menu_content_screen;
static void rs_menu_content(const char *name, const char *last)
{
    /* The title screen also drives the idle movie timer and the Online menus. */
    static const char *const content[] = { "boot", "title", "missionbrief", "missionbriefobjectives", "missioncomm", "campcomm", "gamecomplete", "rollcall",
                                           "mcomstn1", "assstn1", "msrstn1" };
    static const char *const overlay[] = { "helpbar", "mcfx", "dialoguewindow", "vkeybrd", "bgplaque" };     /* drawn over the open screen: no change */
    int i, on = !strncmp(name, "brief", 5);
    for (i = 0; i < (int)(sizeof overlay / sizeof overlay[0]); i++)
        if (!strcmp(name, overlay[i]))
            return;
    if (!strncmp(name, "cafe", 4))                      /* the shared parts library */
        return;
    for (i = 0; i < (int)(sizeof content / sizeof content[0]); i++)
        if (!strcmp(name, content[i]))
            on = 1;
    if (!strcmp(name, "credits"))                       /* the Credits item of Options opens Recomp Settings over it instead */
        on = !strcmp(last, "gamecomplete") || !strcmp(last, "contestpart2") || !strcmp(last, "rollcall");
    if (on != g_menu_content_screen)
        fprintf(stderr, "[MENUANIM] screen %s: %s\n", name, on ? "its own speed" : "the setting's speed");
    g_menu_content_screen = on;
}

static void rs_open_hook(const char *path)
{
    static char last[48];
    char low[160], name[48];
    const char *p;
    size_t i;

    for (i = 0; path[i] && i < sizeof low - 1; i++)
        low[i] = (char)((path[i] >= 'A' && path[i] <= 'Z') ? path[i] + 32 : path[i] == '/' ? '\\' : path[i]);
    low[i] = 0;
    if (strstr(low, "level_a.str") || strstr(low, "loading.viv")) {     /* a level is loading: the free camera ends (new world) */
        extern void game_freecam_levelload(void);
        extern void game_editor_levelload(const char *lowpath);
        if (strstr(low, "level_a.str")) {
            extern volatile int g_gpu_sky_nomoon;
            extern void game_planes_level(const char *lowpath);
            game_planes_level(low);                                           /* SKY PLANES: this level's mix of planes, every plane voice stopped */
            fprintf(stderr, "[LEVELOPEN] %s\n", low);
            g_gpu_sky_nomoon = (strstr(low, "\\1_11\\") || strstr(low, "\\1_15\\")) ? 1 : strstr(low, "\\1_22\\") ? 2 : 0;   /* 2 (Farmhouse Liberation): the level has its own moon, ours is left out, the wet world stays as it was. 1: the two Russian levels (Road to Stalingrad, Climbing Mamayev Hill): their own sky has a moon, and it is snow there, not rain */
        }
        game_freecam_levelload();
        game_editor_levelload(low);
    }
    if (strstr(low, "\\sp\\hud2.xml")) {                                  /* the mission HUD is built: a second time in one level = a mission restart */
        extern void game_editor_hudload(void);
        extern void game_cg_levelload(void);
        game_editor_hudload();
        game_cg_levelload();                                              /* CORPSE GHOST: a restart brings the soldiers back, the old copies go */
    }
    p = strstr(low, "scrns\\");
    if (!p)
        return;
    p += 6;
    for (i = 0; p[i] && p[i] != '.' && i < sizeof name - 1; i++)
        name[i] = p[i];
    name[i] = 0;
    extern void netplay_screen(const char *);
    netplay_screen(name);
    rs_menu_content(name, last);
    /* The Credits item loads the producers' plaque (BGplaque) and then credits; after a return from
     * the overlay Options may not be loaded again at all. So credits opens the overlay unless the
     * end-of-game flow (gameComplete) asked for it. */
    if (!strcmp(name, "credits")) {
        if (strcmp(last, "gamecomplete") && strcmp(last, "contestpart2"))
            rs_open(1, 0, "Credits item of Options");
        return;
    }
    if (!strncmp(name, "pause", 5))
        s_ctx_pause = 1;
    else if (strcmp(name, "bgplaque") && strcmp(name, "helpbar") && strcmp(name, "dialoguewindow")
             && strcmp(name, "mcfx"))
        s_ctx_pause = 0;
    if (strcmp(name, "bgplaque"))
        snprintf(last, sizeof last, "%s", name);
}

/* ---- the label: "Credits" -> "Recomp Settings" -------------------------------
 *
 * The button's text is the key $SP_Credits, looked up in DATA\1\1_99\strings.viv: a small container
 * around a UTF-16 XML table (<localstring name="SP_Credits"><english value="Credits" />...). The game's
 * file is never changed: when the game asks for it, a relabelled copy is made once in
 * xboxdata\patched (next to the game) and opened instead (g_xbox_path_rewrite). The copy has the same
 * size: the 8 extra characters are paid for with the indentation of the following language lines. */
extern void (*g_xbox_path_rewrite)(const WCHAR *rel, WCHAR *host, DWORD host_size);
int game_save_root_w(WCHAR *out, DWORD n);

static size_t rs_wfind(const WCHAR *h, size_t hn, const WCHAR *n)
{
    size_t nl = wcslen(n), i;
    if (nl > hn)
        return (size_t)-1;
    for (i = 0; i + nl <= hn; i++)
        if (h[i] == n[0] && !memcmp(h + i, n, nl * sizeof(WCHAR)))
            return i;
    return (size_t)-1;
}

typedef struct { const WCHAR *key, *old_en, *new_en; } RsPatch;

static const RsPatch k_patch_fe[] = {
    { L"SP_Credits", L"Credits", L"Recomp Settings" },                     /* Options: the Credits item */
};
static const struct { const WCHAR *tail; const char *name; const RsPatch *p; int n; } k_files[] = {
    { L"DATA\\1\\1_99\\strings.viv", "fe",     k_patch_fe,     1 },
};
#define RS_NFILES ((int)(sizeof k_files / sizeof k_files[0]))
static WCHAR s_cached[1][MAX_PATH];

/* In one string table (UTF-16 XML after a byte order mark): the english text of one entry becomes
 * new_en, without changing the file's size -- a longer text takes the indentation of the entry's
 * following language lines, a shorter one is padded with spaces after the element. */
static int rs_patch_entry(unsigned char *buf, size_t size, const RsPatch *pt)
{
    WCHAR k_open[96], k_old[160], k_new[160];
    size_t bom, n, gs, ge, ge2, e, rel, i, o, removed, ol, nl;
    WCHAR *t, *tmp;

    swprintf_s(k_open, 96, L"name=\"%s\">", pt->key);
    swprintf_s(k_old, 160, L"<english value=\"%s\" />", pt->old_en);
    swprintf_s(k_new, 160, L"<english value=\"%s\" />", pt->new_en);
    ol = wcslen(k_old);
    nl = wcslen(k_new);
    for (bom = 0; bom + 1 < size && !(buf[bom] == 0xFF && buf[bom + 1] == 0xFE); bom++)
        ;
    if (bom + 2 >= size || (bom + 2) % 2)
        return 0;
    t = (WCHAR *)(buf + bom + 2);
    n = (size - bom - 2) / 2;
    rel = rs_wfind(t, n, k_open);
    if (rel == (size_t)-1)
        return 0;
    gs = rel + wcslen(k_open);
    rel = rs_wfind(t + gs, n - gs, L"</localstring>");
    ge = rel == (size_t)-1 ? n : gs + rel;
    rel = rs_wfind(t + gs, n - gs, L"</globalstring>");
    ge2 = rel == (size_t)-1 ? n : gs + rel;
    if (ge2 < ge)
        ge = ge2;
    if (ge >= n)
        return 0;
    rel = rs_wfind(t + gs, ge - gs, k_old);
    if (rel == (size_t)-1)
        return 0;
    e = gs + rel;
    tmp = (WCHAR *)malloc((ge - gs + nl + 8) * sizeof(WCHAR));
    if (!tmp)
        return 0;
    o = 0;
    for (i = gs; i < e; i++)
        tmp[o++] = t[i];
    for (i = 0; i < nl; i++)
        tmp[o++] = k_new[i];
    removed = 0;
    for (i = e + ol; i < ge; i++) {
        if (nl > ol && removed < nl - ol && t[i] == L' ' && (t[i - 1] == L'\n' || t[i - 1] == L' ')) {
            removed++;                          /* indentation of the next language lines */
            continue;
        }
        tmp[o++] = t[i];
    }
    if (nl > ol && removed != nl - ol) {
        free(tmp);
        return 0;
    }
    while (o < ge - gs)                         /* a shorter text: pad */
        tmp[o++] = L' ';
    if (o != ge - gs) {
        free(tmp);
        return 0;
    }
    memcpy(t + gs, tmp, o * sizeof(WCHAR));
    free(tmp);
    return 1;
}

/* CROSS-LEVEL WEAPONS (2026-11-21 experiment, RECOMP_LEVELPATCH=1): a level's archive is replaced by mods\recomp\levelpatch\<level>_level_a.str, the same file
 * with the records of a weapon of another level appended (tools\str\merge.py). */
static int rs_all_weapons_level(const WCHAR *level)
{
    for (size_t i = 0; i < _countof(rs_weapon_levels); ++i)
        if (!wcscmp(level, rs_weapon_levels[i])) {
            char l8[8];
            snprintf(l8, sizeof l8, "%ls", level);
            return rs_level_weapons_ready(l8);              /* all three files or none: a sound bank never goes with another archive */
        }
    return 0;
}
static void rs_levelpatch(const WCHAR *rel, WCHAR *host, DWORD host_size)
{
    static const WCHAR tail[] = L"level_a.str";
    WCHAR nrel[MAX_PATH], lvl[40], file[MAX_PATH], full[MAX_PATH];
    size_t rl, j, e, s, k;
    const char *on = getenv("RECOMP_LEVELPATCH");
    extern int netplay_player;
    if (!netplay_player && (!on || *on != '1'))
        return;
    wcsncpy_s(nrel, MAX_PATH, rel, _TRUNCATE);
    for (j = 0; nrel[j]; j++)
        if (nrel[j] == L'/')
            nrel[j] = L'\\';
    if (getenv("RECOMP_ALL_WEAPONS_1_2") && getenv("RECOMP_MP_BAZOOKA_TEST") &&
        !_wcsnicmp(nrel, L"data\\1\\", 7) && wcslen(nrel) > 10) {
        WCHAR bank[MAX_PATH], events[MAX_PATH];
        const WCHAR *sound = wcschr(nrel + 7, L'\\');
        if (!sound || sound - (nrel + 7) >= 40) return;
        int samples = !_wcsicmp(sound, L"\\sound\\scr.abk");
        wcsncpy_s(lvl, 40, nrel + 7, sound - (nrel + 7));
        if (rs_all_weapons_level(lvl) && (samples || !_wcsicmp(sound, L"\\sound\\audio.ubr"))) {
            DWORD len;
            swprintf_s(bank, MAX_PATH, L"mods\\recomp\\levelpatch\\%ls_scr.abk", lvl);
            swprintf_s(events, MAX_PATH, L"mods\\recomp\\levelpatch\\%ls_audio.ubr", lvl);
            if (GetFileAttributesW(bank) == INVALID_FILE_ATTRIBUTES ||
                GetFileAttributesW(events) == INVALID_FILE_ATTRIBUTES)
                return;
            len = GetFullPathNameW(samples ? bank : events, MAX_PATH, full, NULL);
            if (len && len < MAX_PATH) {
                wcscpy_s(host, host_size, full);
                fprintf(stderr, "[LEVELPATCH] %ls -> %ls\n", rel, full);
            }
            return;
        }
    }
    rl = wcslen(nrel);
    if (rl < 14 || _wcsicmp(nrel + rl - 11, tail) || nrel[rl - 12] != L'\\')
        return;
    e = rl - 12;
    for (s = e; s > 0 && nrel[s - 1] != L'\\'; s--)
        ;
    if (e - s < 1 || e - s >= 39)
        return;
    for (k = 0; k < e - s; k++)
        lvl[k] = nrel[s + k];
    lvl[k] = 0;
    if (netplay_player && !wcsncmp(lvl,L"2_",2))
        swprintf_s(file, MAX_PATH, L"lan_hd\\%ls_level_a.str", lvl);
    else if (!on || *on != '1') return;
    else if (getenv("RECOMP_MP_BAZOOKA_TEST")) {
        if (getenv("RECOMP_ALL_WEAPONS_1_2") ? !rs_all_weapons_level(lvl) : wcscmp(lvl, L"1_2"))
            return;
        swprintf_s(file, MAX_PATH, L"mods\\recomp\\levelpatch\\%ls_level_a.str.%ls", lvl,
                   getenv("RECOMP_ALL_WEAPONS_1_2") ? L"allweapons" : L"mpbazooka");
    } else
        swprintf_s(file, MAX_PATH, L"mods\\recomp\\levelpatch\\%s_level_a.str", lvl);
    if (!GetFullPathNameW(file, MAX_PATH, full, NULL) || GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES)
        return;
    wcscpy_s(host, host_size, full);
    fprintf(stderr, "[LEVELPATCH] %ls -> %ls\n", rel, full);
}

static void rs_path_rewrite(const WCHAR *rel, WCHAR *host, DWORD host_size)
{
    static volatile LONG busy;
    size_t rl = wcslen(rel), tl;
    int f, j;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    WCHAR dir[MAX_PATH], out[MAX_PATH], base[MAX_PATH];
    HANDLE h;
    unsigned char *buf;
    DWORD got = 0, wrote = 0;
    ULARGE_INTEGER sz;

    extern int netplay_player;
    /* The front-end archive was indexed before a role was chosen. Use
     * the game's loose screen lookup for the connected menu variants. */
    const WCHAR *leaf = wcsrchr(rel,L'\\');
    extern int netplay_transition;
    extern int netplay_exit_pause(void);
    extern void netplay_exit_unloading(void);
    const WCHAR *exit_movie=netplay_transition==1 ? L"lan_host\\rematch.big" : L"lan_host\\leave.big";
    if ((netplay_exit_pause() || netplay_transition) && leaf && !_wcsicmp(leaf,L"\\mp_pause.big") &&
        GetFileAttributesW(exit_movie)!=INVALID_FILE_ATTRIBUTES) {
        GetFullPathNameW(exit_movie,host_size,host,NULL);
        if (netplay_exit_pause()) netplay_exit_unloading();
        netplay_transition=0;
        fprintf(stderr,"[LAN] returning from match\n");
        return;
    }
    const WCHAR *role=netplay_player==1 ? L"host" : netplay_player==3 ? L"third" : netplay_player==4 ? L"fourth" : L"join";
    if (netplay_player && leaf && !_wcsnicmp(leaf+1,L"MP_",3) &&
        (leaf-rel==5 || (leaf-rel>5 && leaf[-6]==L'\\')) &&
        !_wcsnicmp(leaf-5,L"scrns",5) &&
        _snwprintf_s(base,MAX_PATH,_TRUNCATE,L"lan_%ls%ls",
                     role,leaf)>0 &&
        GetFileAttributesW(base)!=INVALID_FILE_ATTRIBUTES) {
        GetFullPathNameW(base,host_size,host,NULL);
        fprintf(stderr,"[LAN] screen %ls\n",base);
        return;
    }
    const WCHAR *frontend = netplay_player==3 ? L"lan_third.viv" : netplay_player==4 ? L"lan_fourth.viv" : netplay_player == 1 ? L"lan_host.viv" : netplay_player == 2 ? L"lan_join.viv" : L"lan_menu.viv";
    if (rl >= 9 && !_wcsicmp(rel+rl-9,L"mohfe.viv") &&
        GetFileAttributesW(frontend) != INVALID_FILE_ATTRIBUTES) {
        GetFullPathNameW(frontend,host_size,host,NULL);
        fprintf(stderr,"[LAN] Native title menu loaded\n");
        return;
    }
    extern int netplay_seats;
    const wchar_t *hud_file = netplay_seats>=3 ? L"lan_hd\\hudMP4.xml" : L"lan_hd\\hudMP.xml";
    if (netplay_player && leaf && !_wcsicmp(leaf,L"\\hudMP.xml") &&
        GetFileAttributesW(hud_file) != INVALID_FILE_ATTRIBUTES) {
        GetFullPathNameW(hud_file,host_size,host,NULL);
        fprintf(stderr,"[LAN] campaign HUD\n");
        return;
    }
    hudhide_rewrite(rel, host, host_size);
    rs_levelpatch(rel, host, host_size);
    if (!s_enabled)
        return;
    for (f = 0; f < RS_NFILES; f++) {
        tl = wcslen(k_files[f].tail);
        if (rl >= tl && !_wcsicmp(rel + rl - tl, k_files[f].tail))
            break;
    }
    if (f == RS_NFILES)
        return;
    {
        const char *off = getenv("RECOMP_RELABEL");
        if (off && *off == '0')
            return;
    }
    while (InterlockedCompareExchange(&busy, 1, 0))
        Sleep(1);
    if (s_cached[f][0]) {
        wcscpy_s(host, host_size, s_cached[f]);
        InterlockedExchange(&busy, 0);
        return;
    }
    if (!GetFileAttributesExW(host, GetFileExInfoStandard, &fa))
        goto done;
    sz.LowPart = fa.nFileSizeLow;
    sz.HighPart = fa.nFileSizeHigh;
    if (!game_save_root_w(base, MAX_PATH))
        goto done;
    swprintf_s(dir, MAX_PATH, L"%s\\patched", base);
    CreateDirectoryW(dir, NULL);
    swprintf_s(out, MAX_PATH, L"%s\\strings_%S_%lu_%08lx_v2.viv", dir, k_files[f].name, (unsigned long)sz.LowPart,
               (unsigned long)fa.ftLastWriteTime.dwLowDateTime);
    if (GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) {
        int okn = 0;
        h = CreateFileW(host, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE)
            goto done;
        buf = (unsigned char *)malloc(sz.LowPart);
        if (!buf || !ReadFile(h, buf, sz.LowPart, &got, NULL) || got != sz.LowPart) {
            CloseHandle(h);
            free(buf);
            goto done;
        }
        CloseHandle(h);
        for (j = 0; j < k_files[f].n; j++) {
            int ok = rs_patch_entry(buf, got, &k_files[f].p[j]);
            okn += ok;
            fprintf(stderr, "[SETTINGS] relabel %S in %s: %s\n", k_files[f].p[j].key, k_files[f].name,
                    ok ? "done" : "text not found");
        }
        if (okn) {
            WCHAR tmpf[MAX_PATH];
            swprintf_s(tmpf, MAX_PATH, L"%s.tmp", out);
            h = CreateFileW(tmpf, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                int ok = WriteFile(h, buf, got, &wrote, NULL) && wrote == got;
                CloseHandle(h);
                if (ok)
                    MoveFileExW(tmpf, out, MOVEFILE_REPLACE_EXISTING);
            }
        }
        free(buf);
    }
    if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) {
        wcscpy_s(s_cached[f], MAX_PATH, out);
        wcscpy_s(host, host_size, s_cached[f]);
    }
done:
    InterlockedExchange(&busy, 0);
}

extern ptrdiff_t g_xbox_mem_offset;

static int rs_game_in_front(void)
{
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    if (!fg)
        return 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

/* F1 in any screen, in play too (the game keeps running under the panel, its controls are held); the pad's
 * Y on a pause screen (it is free there). */
static DWORD WINAPI rs_hotkey_thread(LPVOID unused)
{
    HMODULE xm = LoadLibraryExA("xinput1_4.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    RsXGet get = xm ? (RsXGet)GetProcAddress(xm, "XInputGetState") : NULL;
    int prev_y = 0, prev_f1 = 0, prev_f9 = 0;
    (void)unused;
    for (;;) {
        int f1, f9, y = 0, menu;
        Sleep(30);
        if (s_open || !rs_game_in_front()) {
            prev_y = prev_f1 = prev_f9 = 1; /* a key held while this was up is not a press */
            continue;
        }
        menu = g_xbox_mem_offset && *(const volatile unsigned char *)((uintptr_t)g_xbox_mem_offset + 0x378964u) == 1;
        f1 = (GetAsyncKeyState(VK_F1) & 0x8000) != 0;
        if (get && s_ctx_pause) {
            RsXState st;
            if (get(0, &st) == ERROR_SUCCESS)
                y = (st.pad.wButtons & 0x8000) != 0;
        }
        if ((f1 && !prev_f1) || (menu && y && !prev_y))
            rs_open(0, f1, f1 ? (menu ? "F1 in a menu" : "F1 in play") : "Y on a pause screen");
        f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;                     /* replaced textures On/Off, same as the settings row */
        if (f9 && !prev_f9 && !netplay_active) {
            texdec_texmod_set(!texdec_texmod_get());
            recomp_osd_show(texdec_texmod_get() ? "Replaced textures: On  (F9)" : "Replaced textures: Off  (F9)");
            rs_save();
        }
        prev_f9 = f9;
        prev_f1 = f1;
        prev_y = y;
    }
}

static void rs_lan_pause(void)
{
    if (!s_open && GetTickCount()-s_closed_tick>400)
        rs_open(0,1,"LAN pause");
}

void rs_install(void)
{
    extern void (*netplay_pause)(void);
    extern void (*netplay_notice)(const char *);
    netplay_pause=rs_lan_pause;
    extern void (*netplay_board)(const char *);
    extern void recomp_lan_board(const char *);
    extern void (*netplay_preview)(int);
    extern void recomp_lan_preview(int);
    netplay_preview=recomp_lan_preview;
    netplay_board=recomp_lan_board;
    netplay_notice=recomp_osd_show;
    extern int (*g_net_address_key)(unsigned);
    extern int net_address_key(unsigned);
    g_net_address_key = net_address_key;
    if (s_enabled) {
        g_xbox_open_hook = rs_open_hook;
        g_xbox_path_rewrite = rs_path_rewrite;
        (void)hudhide_get(0);               /* reads the switches and sets the HUD picture cells before the first draw */
        CloseHandle(CreateThread(NULL, 0, rs_hotkey_thread, NULL, 0, NULL));
    }
}
