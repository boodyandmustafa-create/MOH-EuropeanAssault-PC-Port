/* The size of a blood-flow patch, shared by blood_flow.c (the image) and blood_stain.c (the wall probes). 2026-12-11: 1.0 m wide x 1.5 m high (was 0.5 x 1.0),
 * the hit sits 51 cm from the top, so a big stain has room all round it and the drips still have 1 m to run. nv2a_gpu.c has its own copy of the
 * two image sizes (the textures) and the picture's aspect. */
#ifndef BLOOD_FLOW_DIMS_H
#define BLOOD_FLOW_DIMS_H
#define BF_W 512
#define BF_H 768
#define BF_CELL (0.5f / 256.0f)               /* metres per cell (about 2 mm, as before) */
#define BF_CX 256.0f                          /* the hit: column 256 (the middle), row 256 */
#define BF_CY 256.0f
#define BF_PROBES_X 11                        /* wall probes over the patch: 11 across x 16 down (10 cm apart) */
#define BF_PROBES_Y 16
#define BF_PROBE_HITS 38                      /* of the probes: the wall must be under at least this many (the old 14 of 66 share) */
#endif
