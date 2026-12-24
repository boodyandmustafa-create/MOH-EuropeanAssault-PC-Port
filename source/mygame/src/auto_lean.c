/* AUTO LEAN: near the edge of a wall / crate the view leans round it by itself (modern Call of Duty style). Only the DETECTION lives here (ed_cast is
 * static in map_editor.c, so this file is included by game_patches.c after echo.c); the camera / gun tilt is applied in recomp_manual.c, which asks
 * game_autolean_target() once a frame and blends towards the answer (+1 = lean right, -1 = left).
 *
 * Rays: a fan of 9 from WAIST height (crates are lower than the eye), -90..+90 degrees round the view direction in 22.5 steps, 3 m long, 3 rays a frame.
 * Ray i points at angle (i - 4) * 22.5 to the LEFT of forward (i = 0 is 90 degrees right, 8 is 90 degrees left).
 *
 * EDGE = neighbouring rays (near, other): near hits within 1.4 m, the other misses or goes >= 1.0 m farther, AND the surface the near ray hit really
 * ends there: the ray next to the near one (on the obstacle side) also hits, the line through the two hit points is crossed by the open ray within
 * 3 m. A wall running PAST you (parallel) never crosses the open ray, so it is no edge (a plain depth jump fired on every wall within half a metre).
 *
 * SIDE = the side of the edge: the edge's bearing (pair middle) right of the view -> lean right, left -> left. Only an edge nearly straight ahead
 * (the two centre pairs: hiding behind a crate) leans towards the OPEN side, the way you peek round it.
 *
 * Steadiness: the same side for 150 ms before it starts, kept 300 ms after the edge is lost, never flips left <-> right without passing through zero.
 * Forward / right use the player's yaw (pc + 0x110 + pi/2, same convention as the whiz and grenade icons): forward (cos, sin), right (sin, -cos).
 * The camera matrix's own forward / right (given by the caller) are only compared in the log ([AUTOLEAN] chk, 1.00 = same axes). */

#define AL_N 9
#define AL_LEN 3.0f
#define AL_NEAR 1.4f
#define AL_JUMP 1.0f

static float s_al_d[AL_N];                      /* hit distance along the ray (metres), AL_LEN = nothing */
static int   s_al_i;
static int   s_al_log = -1;
static int   s_al_side;                         /* committed side: -1 left, 0 none, +1 right */
static int   s_al_cand;
static unsigned long long s_al_cand_t, s_al_seen_t;
static float s_al_k;                            /* strength 0..1 of the last edge */
static int   s_al_e_near, s_al_e_open;          /* the last accepted edge's rays (near = the wall, open = past its end), for the weapon mount (high_recoil.c) */
static float s_al_e_nr;                         /* ... and how far the wall is along its ray */
static unsigned long long s_al_e_t;             /* when an edge was last accepted (ms) */

float game_autolean_target(float speed, const float *cam_fwd, const float *cam_right)
{
    uint32_t pc = game_pc_get();
    float p[3], org[3], yaw, best = 1e9f, fxy, rxy;
    int n, i, raw = 0, why = 0;
    float rawk = 0.0f;
    unsigned long long now = GetTickCount64();

    if (!ed_ptr(pc) || !ed_ptr(MEM32(0x3DEA20u))) {
        s_al_side = 0;
        return 0.0f;
    }
    p[0] = ed_f(pc + 0x90); p[1] = ed_f(pc + 0x94); p[2] = ed_f(pc + 0x98);
    if (!(fabsf(p[0]) > 0.001f || fabsf(p[1]) > 0.001f) || p[0] != p[0] || p[1] != p[1] || p[2] != p[2]) {
        s_al_side = 0;
        return 0.0f;
    }
    yaw = ed_f(pc + 0x110) + 1.5707963f;
    if (yaw != yaw)
        return 0.0f;
    org[0] = p[0]; org[1] = p[1]; org[2] = p[2] + 0.6f;
    for (n = 0; n < 3; n++) {                   /* three rays this frame */
        float a, to[3], f;
        uint32_t ob = 0;
        i = s_al_i;
        s_al_i = (s_al_i + 1) % AL_N;
        a = yaw - 1.5707963f + (float)i * 0.3926991f;     /* i = 0: 90 degrees to the right (right = yaw - 90), 4: ahead, 8: 90 degrees to the left */
        to[0] = org[0] + cosf(a) * AL_LEN;
        to[1] = org[1] + sinf(a) * AL_LEN;
        to[2] = org[2];
        f = ed_cast(org, to, 0x4006u, &ob);
        if (f < 0.0f || f >= 0.999f || (ed_ptr(ob) && MEM32(ob) == 0x317008u))
            f = 1.0f;                           /* nothing, or a soldier: open */
        s_al_d[i] = f * AL_LEN;
    }
    if (speed < 2.2f) {
        for (i = 0; i + 1 < AL_N; i++) {
            float d0 = s_al_d[i], d1 = s_al_d[i + 1];
            int near_i = d0 < d1 ? i : i + 1, open_i = d0 < d1 ? i + 1 : i;
            int side_i = near_i + (near_i - open_i);     /* the ray on the obstacle's side of the near one */
            float nr = s_al_d[near_i], fr = s_al_d[open_i];
            float x1, y1, x2, y2, ux, uy, ex, ey, den, t, k;
            if (!(nr < AL_NEAR && fr - nr > AL_JUMP && nr < best))
                continue;
            if (side_i < 0 || side_i >= AL_N || s_al_d[side_i] >= AL_LEN - 0.01f) {
                why = 1;                        /* no second hit point: a pole or the end of the fan, no surface to test */
                continue;
            }
            /* body frame: x forward, y left; ray j at angle (j - 4) * 22.5 degrees */
            {
                float a1 = (float)(near_i - 4) * 0.3926991f, a2 = (float)(side_i - 4) * 0.3926991f, ao = (float)(open_i - 4) * 0.3926991f;
                x1 = nr * cosf(a1); y1 = nr * sinf(a1);
                x2 = s_al_d[side_i] * cosf(a2); y2 = s_al_d[side_i] * sinf(a2);
                ux = cosf(ao); uy = sinf(ao);
            }
            ex = x1 - x2; ey = y1 - y2;         /* the surface line direction: P1 + s * e */
            /* open ray t * u meets the line: t * u = P1 + s * e  ->  t = cross(P1, e) / cross(u, e) */
            den = ux * ey - uy * ex;
            if (fabsf(den) < 1e-3f) {
                why = 2;                        /* parallel: a wall running past */
                continue;
            }
            t = (x1 * ey - y1 * ex) / den;
            if (!(t > 0.1f && t < AL_LEN)) {
                why = 2;
                continue;
            }
            best = nr;
            s_al_e_near = near_i; s_al_e_open = open_i; s_al_e_nr = nr;
            k = (AL_NEAR - nr) / 0.8f;
            rawk = k > 1.0f ? 1.0f : k;
            {
                float mid = (float)i + 0.5f;    /* pair middle: below 4 = right of the view, above 4 = left */
                if (fabsf(mid - 4.0f) < 1.0f)   /* straight ahead (hiding behind it): lean to the open side */
                    raw = open_i > near_i ? -1 : 1;
                else
                    raw = mid < 4.0f ? 1 : -1;
            }
            why = 0;
        }
    }
    if (raw != 0)
        s_al_e_t = now;
    /* steadiness */
    if (raw != 0 && raw == s_al_side) {
        s_al_seen_t = now;
        s_al_k = rawk;
    } else if (raw != 0 && s_al_side == 0) {
        if (s_al_cand != raw) {
            s_al_cand = raw;
            s_al_cand_t = now;
        } else if (now - s_al_cand_t >= 150ull) {
            s_al_side = raw;
            s_al_seen_t = now;
            s_al_k = rawk;
        }
    } else if (raw == 0) {
        s_al_cand = 0;
    }
    if (s_al_side != 0 && now - s_al_seen_t > 300ull)
        s_al_side = 0;                          /* edge gone for 300 ms (also what a flip left <-> right goes through) */
    if (raw != 0 && s_al_side != 0 && raw != s_al_side && now - s_al_seen_t > 150ull)
        s_al_side = 0;                          /* the other side has been asked for a while: through zero */
    if (s_al_log < 0) {
        const char *e = getenv("RECOMP_AUTOLEAN_LOG");
        s_al_log = e && *e == '1';
    }
    if (s_al_log) {
        static unsigned lc;
        float fc = 0.0f, rc = 0.0f;
        fxy = cosf(yaw); rxy = sinf(yaw);
        if (cam_fwd && cam_right) {             /* camera axes against the yaw's: 1.00 = the same, -1.00 = mirrored */
            fc = cam_fwd[0] * fxy + cam_fwd[1] * rxy;
            rc = cam_right[0] * rxy + cam_right[1] * -fxy;
        }
        if ((lc++ % 30u) == 0)
            fprintf(stderr, "[AUTOLEAN] d %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f speed %.2f raw %d (rej %d) side %d k %.2f chk fwd %.2f right %.2f\n",
                    (double)s_al_d[0], (double)s_al_d[1], (double)s_al_d[2], (double)s_al_d[3], (double)s_al_d[4],
                    (double)s_al_d[5], (double)s_al_d[6], (double)s_al_d[7], (double)s_al_d[8], (double)speed, raw, why, s_al_side,
                    (double)s_al_k, (double)fc, (double)rc);
    }
    return (float)s_al_side * s_al_k;
}
