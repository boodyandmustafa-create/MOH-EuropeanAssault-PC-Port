/*
 * Water on the first-person weapon: a second copy of the lens-water simulation (lens_water.c, same code, compiled with LW_WEAPON) that keeps its own
 * map for the gun and the hands. The gun is locked to the camera, so the screen is its own space: nv2a_gpu.c bends the picture through this map
 * only where the weapon's depth mask says there is gun. The Weapon rain setting and the weapon's wetness drive it (nv2a_gpu.c).
 */
#define LW_WEAPON 1
#define lens_water_set_pause_cb wpn_water_set_pause_cb
#define lens_water_param_get    wpn_water_param_get
#define lens_water_param_set    wpn_water_param_set
#define lens_water_preview      wpn_water_preview
#define lens_water_blood        wpn_water_blood
#define lens_water_blood_plane  wpn_water_blood_plane
#define lens_water_bend_scale   wpn_water_bend_scale
#define lens_water_circle       wpn_water_circle
#define lens_water_look         wpn_water_look
#define lens_water_motion       wpn_water_motion
#define lens_water_rain         wpn_water_rain
#define lens_water_clear        wpn_water_clear
#define lens_water_set_view     wpn_water_set_view
#define lens_water_active       wpn_water_active
#define lens_water_acquire      wpn_water_acquire
#define lens_water_release      wpn_water_release
#include "lens_water.c"
