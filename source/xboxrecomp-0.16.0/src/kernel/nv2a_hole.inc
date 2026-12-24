/* BULLET HOLES (Recomp Settings "Hit marks on bodies", ai_tuning.c): every bullet that hits a soldier leaves a torn, blood-rimmed hole on his
 * clothes or skin, alive or dead. Included from nv2a_pb_exec.c (it uses that file's statics).
 *
 * Where: the game thread gives the world point of the hit (the hit volume, which lies a few cm off the skin) and the shooter's eye. The next
 * soldier draws are searched with the ray eye -> hit point against the body's real triangles (skinned with the draw's own bone matrices and
 * world matrix); the triangle nearest the hit point along the ray is the one the player aimed at. Without an eye the nearest vertex is used.
 * What: 37 points (centre + 3 rings of 12) are laid on the real surface in the bind pose, each one on the triangle under it, so the mark
 * follows the body's curve instead of floating over it as a flat disc. Each point keeps its own bone value, so it moves with the soldier
 * and bends with the pose. The picture is a procedural torn-cloth hole with a shaded inner wall and a raised lip (alpha blended).
 * Cost: one early return per soldier draw while no hit and no mark exists. */
#define HM_MAX 96
#define HM_PEND 8
#define HM_PER 12
#define HM_NV 37                            /* the centre and three rings of twelve */
#define HM_NI 360                           /* 12 + 2 x 24 triangles, each in both windings */
#define HM_LIFT 0.005f                      /* metres off the surface (the points sit on it) */
#define HM_TEX_SLOT 1031u                   /* the GPU texture slot after the heal bandage's (GPU_TEX_SLOTS is one larger) */
typedef struct { float p[3], n[3], bone; } HmV;
typedef struct { uint64_t hash; float bone, p[3], n[3], size, rot, lift, apos[3]; uint64_t seen_ns, tried[8]; uint64_t bleed_ns, next_ns; int on, ntried; HmV v[HM_NV]; } HoleMk;
typedef struct { float w[3], eye[3], size, score, dist; int hasray; uint64_t t_ns; HoleMk c; int have, dead; } HolePend;
static HoleMk s_hm[HM_MAX];
static HolePend s_hp[HM_PEND];
static HoleMk s_hm_q[HM_PER];
static int s_hm_nq, s_hm_cnt, s_hp_n;
static volatile LONG s_hm_live;
static SRWLOCK s_hm_lock = SRWLOCK_INIT;
static uint32_t *s_hm_px;
static uint32_t s_hm_off[12], s_hm_w[12], s_hm_h[12], s_hm_nl;
static int s_hm_state;
static float *s_hm_wp;                      /* this draw's vertices in the world (3 floats each) */
static uint8_t *s_hm_wv;
static uint32_t s_hm_wcap;
extern int game_cloth_fx_get(void);

static void hole_clear(void)
{
    AcquireSRWLockExclusive(&s_hm_lock);
    memset(s_hm, 0, sizeof s_hm);
    s_hp_n = 0; s_hm_cnt = 0; s_hm_nq = 0;
    s_hm_live = 0;
    ReleaseSRWLockExclusive(&s_hm_lock);
}

/* the game thread: a bullet hit a soldier at this world point, fired from this eye (size 1 = a rifle bullet; an eye that is not finite = unknown) */
void nv2a_hole_add(float x, float y, float z, float size, float ex, float ey, float ez, int dead)
{
    uint64_t now = xbox_HostNowNs();
    AcquireSRWLockExclusive(&s_hm_lock);
    if (s_hp_n < HM_PEND) {
        HolePend *hp = &s_hp[s_hp_n++];
        memset(hp, 0, sizeof *hp);
        hp->w[0] = x; hp->w[1] = y; hp->w[2] = z;
        hp->eye[0] = ex; hp->eye[1] = ey; hp->eye[2] = ez;
        hp->hasray = (ex - ex == 0.0f && ey - ey == 0.0f && ez - ez == 0.0f) && ((ex - x) * (ex - x) + (ey - y) * (ey - y) + (ez - z) * (ez - z) > 0.09f);
        hp->dist = hp->hasray ? sqrtf((ex - x) * (ex - x) + (ey - y) * (ey - y) + (ez - z) * (ez - z)) : 3.0f;
        hp->size = size;
        hp->dead = dead;
        hp->score = 9.0f;
        hp->t_ns = now;
        s_hm_live = s_hp_n + 1;
    }
    ReleaseSRWLockExclusive(&s_hm_lock);
}

/* the picture: a dark deep hole with a shaded wall, a raised frayed lip lit from the upper left, and blood soaked into the cloth round it */
static int hole_tex_get(void)
{
    uint32_t w = 64, h = 64, total = 0, l, x, y;
    uint32_t *px;
    if (s_hm_state)
        return s_hm_state > 0;
    s_hm_state = -1;
    px = (uint32_t *)malloc((size_t)w * h * 4);
    if (!px)
        return 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            float dx = ((float)x + 0.5f) / (float)w * 2.0f - 1.0f, dy = ((float)y + 0.5f) / (float)h * 2.0f - 1.0f;
            float r = sqrtf(dx * dx + dy * dy), an = atan2f(dy, dx), cr, cg, cb, ca;
            uint32_t ai = (uint32_t)((an + 3.14159265f) * 5.0f);
            float rag = 0.27f + 0.07f * dc_noise(ai, 3u) + 0.04f * dc_noise(ai * 3u + 1u, 9u);       /* the torn edge of the hole */
            float n = 0.5f + 0.5f * dc_noise(x * 5u + 1u, y * 3u + 7u), m = 0.5f + 0.5f * dc_noise(x / 2u + 4u, y / 2u + 9u);
            float lit = -(dx + dy) * 0.7071f;       /* +1 towards the upper left, where the light is */
            if (r < rag) {                          /* the hole: black-red deep inside, the wall facing away from the light catches a little red */
                float depth = 1.0f - r / rag;       /* 1 at the centre */
                float wall = (1.0f - depth) * (lit < 0.0f ? -lit : 0.0f);
                cr = 0.015f + 0.05f * n * (1.0f - depth) + 0.20f * wall; cg = 0.002f + 0.01f * m * wall; cb = 0.004f + 0.01f * m * wall; ca = 1.0f;
            } else if (r < rag + 0.12f + 0.05f * m) {   /* the torn rim: frayed, red-brown fibres, thicker and lighter where the lip faces the light */
                float f = (r - rag) / 0.15f, k = 1.0f + 0.45f * lit * (1.0f - f);
                cr = (0.24f - 0.08f * f + 0.10f * n) * k; cg = (0.025f + 0.03f * m) * k; cb = (0.02f + 0.025f * m) * k; ca = (1.0f - 0.15f * f) * (0.8f + 0.2f * n);
            } else {                                /* the blood that soaked the cloth around it, ragged and fading out */
                float f = (r - rag - 0.14f) / (0.97f - rag - 0.14f), e = 1.0f - (f < 0.0f ? 0.0f : f);
                float spk = 0.55f + 0.45f * dc_noise(x * 11u + 2u, y * 13u + 5u);
                cr = 0.20f + 0.08f * n; cg = 0.012f; cb = 0.012f;
                ca = r > 0.97f ? 0.0f : e * e * 0.90f * (0.55f + 0.45f * m) * spk;
            }
            if (cr > 1.0f) cr = 1.0f;
            if (ca < 0.0f) ca = 0.0f;
            if (ca > 1.0f) ca = 1.0f;
            px[y * w + x] = ((uint32_t)(ca * 255.0f) << 24) | ((uint32_t)(cr * 255.0f) << 16) | ((uint32_t)(cg * 255.0f) << 8) | (uint32_t)(cb * 255.0f);
        }
    s_hm_nl = 0;
    {
        uint32_t cw = w, ch = h;
        for (l = 0; l < 12; l++) {
            s_hm_off[l] = total; s_hm_w[l] = cw; s_hm_h[l] = ch;
            total += cw * ch;
            s_hm_nl++;
            if (cw == 1 && ch == 1)
                break;
            cw = cw > 1 ? cw / 2 : 1;
            ch = ch > 1 ? ch / 2 : 1;
        }
    }
    {
        uint32_t *all = (uint32_t *)malloc((size_t)total * 4);
        uint32_t off = 0;
        if (!all) {
            free(px);
            return 0;
        }
        memcpy(all, px, (size_t)w * h * 4);
        for (l = 1; l < s_hm_nl; l++) {                         /* each level: the average of four texels of the one above */
            const uint32_t *src = all + s_hm_off[l - 1];
            uint32_t *dst = all + s_hm_off[l], sw = s_hm_w[l - 1], sh = s_hm_h[l - 1];
            for (y = 0; y < s_hm_h[l]; y++)
                for (x = 0; x < s_hm_w[l]; x++) {
                    uint32_t a = 0, r2 = 0, g = 0, b = 0, k;
                    for (k = 0; k < 4; k++) {
                        uint32_t sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1), c;
                        if (sx >= sw) sx = sw - 1;
                        if (sy >= sh) sy = sh - 1;
                        c = src[sy * sw + sx];
                        a += c >> 24; r2 += (c >> 16) & 255u; g += (c >> 8) & 255u; b += c & 255u;
                    }
                    dst[y * s_hm_w[l] + x] = ((a / 4u) << 24) | ((r2 / 4u) << 16) | ((g / 4u) << 8) | (b / 4u);
                }
        }
        (void)off;
        free(px);
        s_hm_px = all;
    }
    s_hm_state = 1;
    return 1;
}

/* Moller-Trumbore, both sides: the ray o + t d against the triangle a b c; t, and the weights u of b and v of c */
static int hm_ray_tri(const float *o, const float *d, const float *a, const float *b, const float *c, float *t, float *u, float *v)
{
    float e1[3], e2[3], pv[3], tv[3], qv[3], det, inv;
    int k;
    for (k = 0; k < 3; k++) { e1[k] = b[k] - a[k]; e2[k] = c[k] - a[k]; tv[k] = o[k] - a[k]; }
    pv[0] = d[1] * e2[2] - d[2] * e2[1]; pv[1] = d[2] * e2[0] - d[0] * e2[2]; pv[2] = d[0] * e2[1] - d[1] * e2[0];
    det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
    if (fabsf(det) < 1e-10f)
        return 0;
    inv = 1.0f / det;
    *u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
    if (*u < 0.0f || *u > 1.0f)
        return 0;
    qv[0] = tv[1] * e1[2] - tv[2] * e1[1]; qv[1] = tv[2] * e1[0] - tv[0] * e1[2]; qv[2] = tv[0] * e1[1] - tv[1] * e1[0];
    *v = (d[0] * qv[0] + d[1] * qv[1] + d[2] * qv[2]) * inv;
    if (*v < 0.0f || *u + *v > 1.0f)
        return 0;
    *t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
    return 1;
}

/* the mark's 37 points on the surface (bind pose): the mark's centre m->p, normal m->n and size are set; every point is put on the triangle
 * of this draw that lies under it (along the normal, within 6 cm), with that triangle's normal and the bone of its nearest vertex */
/* A BULLET IN A DEAD BODY BLEEDS (2026-12-16; RECOMP_CORPSE_SPURT=0 off): the new mark spurts for 1.2 s from where it really is this frame
 * (its own bone and the body's matrix, so it follows a body that is still moving), out along the surface, a little upwards. The streaks
 * stain the floor where they land (blood_puff.c -> game_jet_mark_push). */
#define HM_BLEED_NS 1200000000ull
typedef struct { float p[3], d[3], press; int first; } HmSpurt;
static int hole_spurt_on(void)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("RECOMP_CORPSE_SPURT"); v = !(e && e[0] == '0'); }
    return v;
}
static int hole_spurt_at(HoleMk *m, const float (*c)[4], const float *A, uint64_t now, HmSpurt *o)
{
    int row = (int)(m->bone + 96.5f), j, k;
    float q[3], nn[3], d[3], l, age;
    if (!m->bleed_ns || now - m->bleed_ns > HM_BLEED_NS) { m->bleed_ns = 0; return 0; }
    if (now < m->next_ns || row < 0 || row > 4 * DC_NB - 4)
        return 0;
    o->first = !m->next_ns;
    m->next_ns = now + 16000000ull;                              /* ~60 a second, whatever the frame rate */
    for (j = 0; j < 3; j++) {
        q[j] = c[row + j][0] * m->p[0] + c[row + j][1] * m->p[1] + c[row + j][2] * m->p[2] + c[row + j][3];
        nn[j] = c[row + j][0] * m->n[0] + c[row + j][1] * m->n[1] + c[row + j][2] * m->n[2];
    }
    for (j = 0; j < 3; j++) {
        o->p[j] = A[j * 4] * q[0] + A[j * 4 + 1] * q[1] + A[j * 4 + 2] * q[2] + A[j * 4 + 3];
        d[j] = A[j * 4] * nn[0] + A[j * 4 + 1] * nn[1] + A[j * 4 + 2] * nn[2];
    }
    d[2] += 0.45f;
    l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(l > 1e-4f) || !(o->p[0] - o->p[0] == 0.0f))
        return 0;
    for (k = 0; k < 3; k++) { o->d[k] = d[k] / l; o->p[k] += o->d[k] * 0.015f; }
    age = (float)(now - m->bleed_ns) / (float)HM_BLEED_NS;
    o->press = (1.0f - age) * (0.45f + 0.20f * sinf(age * 22.0f));  /* dying down, with a weak pulse */
    return 1;
}

static int hole_surface(HoleMk *m, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    uint32_t nuse = pg->nused, t3, nn = 0, near_t[256];
    int f0 = 0;                                 /* 1: the centre point lies on a triangle of this draw */
    float u[3], w[3], ref[3] = { 0.0f, 0.0f, 1.0f }, l, R = 0.045f * m->size;
    int i, k;
    if (fabsf(m->n[2]) > 0.9f) { ref[0] = 1.0f; ref[2] = 0.0f; }
    u[0] = m->n[1] * ref[2] - m->n[2] * ref[1]; u[1] = m->n[2] * ref[0] - m->n[0] * ref[2]; u[2] = m->n[0] * ref[1] - m->n[1] * ref[0];
    l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (l < 1e-4f) { u[0] = 1.0f; u[1] = u[2] = 0.0f; l = 1.0f; }
    u[0] /= l; u[1] /= l; u[2] /= l;
    w[0] = m->n[1] * u[2] - m->n[2] * u[1]; w[1] = m->n[2] * u[0] - m->n[0] * u[2]; w[2] = m->n[0] * u[1] - m->n[1] * u[0];
    for (t3 = 0; t3 + 2 < gi_n && nn < 256; t3 += 3) {             /* the triangles round the centre */
        float cen[3] = { 0.0f, 0.0f, 0.0f };
        int ok = 1;
        for (k = 0; k < 3; k++) {
            uint32_t ix = gi[t3 + (uint32_t)k];
            const float *p;
            if (ix >= vin_n) { ok = 0; break; }
            p = pg->vin[(size_t)ix * nuse + pg->slot[0]];
            cen[0] += p[0]; cen[1] += p[1]; cen[2] += p[2];
        }
        if (ok) {
            float dx = cen[0] / 3.0f - m->p[0], dy = cen[1] / 3.0f - m->p[1], dz = cen[2] / 3.0f - m->p[2];
            if (dx * dx + dy * dy + dz * dz < 0.2f * 0.2f)
                near_t[nn++] = t3;
        }
    }
    for (i = 0; i < HM_NV; i++) {
        int ring = i ? (i - 1) / 12 + 1 : 0, jj = i ? (i - 1) % 12 : 0, found = 0;
        float rr = R * (float)ring / 3.0f, a = 0.5235988f * (float)jj, ca = cosf(a), sa = sinf(a), q[3], o[3], best = 0.06f, sbest = 0.0f;
        uint32_t tb = 0, j;
        float ub = 0.0f, vb2 = 0.0f;
        HmV *hv = &m->v[i];
        for (k = 0; k < 3; k++) {
            q[k] = m->p[k] + (u[k] * ca + w[k] * sa) * rr;
            o[k] = q[k] - m->n[k] * 0.06f;
        }
        for (j = 0; j < nn; j++) {
            const float *pa = pg->vin[(size_t)gi[near_t[j]] * nuse + pg->slot[0]], *pb = pg->vin[(size_t)gi[near_t[j] + 1] * nuse + pg->slot[0]], *pc = pg->vin[(size_t)gi[near_t[j] + 2] * nuse + pg->slot[0]];
            float tt, uu, vv;
            if (hm_ray_tri(o, m->n, pa, pb, pc, &tt, &uu, &vv) && fabsf(tt - 0.06f) < best) {
                best = fabsf(tt - 0.06f);
                sbest = tt - 0.06f;
                tb = near_t[j]; ub = uu; vb2 = vv;
                found = 1;
            }
        }
        if (i == 0)
            f0 = found;
        if (found) {
            const float *na = pg->vin[(size_t)gi[tb] * nuse + pg->slot[3]], *nb = pg->vin[(size_t)gi[tb + 1] * nuse + pg->slot[3]], *nc = pg->vin[(size_t)gi[tb + 2] * nuse + pg->slot[3]];
            float w0 = 1.0f - ub - vb2, nl, dom = w0;
            int di = 0;
            if (ub > dom) { dom = ub; di = 1; }
            if (vb2 > dom) { dom = vb2; di = 2; }
            for (k = 0; k < 3; k++) {
                hv->p[k] = q[k] + m->n[k] * sbest;
                hv->n[k] = na[k] * w0 + nb[k] * ub + nc[k] * vb2;
            }
            nl = sqrtf(hv->n[0] * hv->n[0] + hv->n[1] * hv->n[1] + hv->n[2] * hv->n[2]);
            if (nl > 1e-4f) {
                hv->n[0] /= nl; hv->n[1] /= nl; hv->n[2] /= nl;
            } else {
                hv->n[0] = m->n[0]; hv->n[1] = m->n[1]; hv->n[2] = m->n[2];
            }
            if (hv->n[0] * m->n[0] + hv->n[1] * m->n[1] + hv->n[2] * m->n[2] < 0.0f) {
                hv->n[0] = -hv->n[0]; hv->n[1] = -hv->n[1]; hv->n[2] = -hv->n[2];
            }
            hv->bone = pg->vin[(size_t)gi[tb + (uint32_t)di] * nuse + pg->slot[4]][0];
        } else {                                                    /* nothing under this point: it stays in the plane, on the centre's bone */
            for (k = 0; k < 3; k++) {
                hv->p[k] = q[k];
                hv->n[k] = m->n[k];
            }
            hv->bone = m->bone;
        }
    }
    return f0;
}

/* every soldier draw (nins 34, five inputs), before it is drawn: resolve the pending hits against this body, queue this draw's marks */
static void hole_hook(const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    const float (*c)[4] = pg->consts;
    float A[16];
    uint32_t v, nuse = pg->nused;
    uint64_t hash, now;
    int i, k, nq = 0, nsp = 0;
    HmSpurt sp[4];
    s_hm_nq = 0;
    if (!s_hm_live)
        return;
    if (pg->nins != 34 || s_u_used != 0x1Fu || pg->weapon || !c || !vin_n || nuse != 5u || !pg->vin || !game_cloth_fx_get() || !gi || !gi_n)      /* !gi_n: the draw was dropped (blown apart) */
        return;
    for (k = 0; k < 16; k++)
        A[k] = c[168 + (k >> 2)][k & 3];
    if (A[12] != 0.0f || A[13] != 0.0f || A[14] != 0.0f || A[15] != 1.0f)
        return;
    {
        float l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
        if (l1 < 0.96f || l1 > 1.04f)
            return;
    }
    hash = gh_hash(pg, vin_n, gi_n);
    now = xbox_HostNowNs();
    AcquireSRWLockExclusive(&s_hm_lock);
    if (s_hp_n) {                                       /* this body's vertices in the world: bone matrix, then the body's */
        if (vin_n > s_hm_wcap) {
            float *nw = (float *)realloc(s_hm_wp, (size_t)vin_n * 3 * sizeof(float));
            uint8_t *nv2 = (uint8_t *)realloc(s_hm_wv, vin_n);
            if (nw) s_hm_wp = nw;
            if (nv2) s_hm_wv = nv2;
            if (nw && nv2)
                s_hm_wcap = vin_n;
        }
        if (vin_n <= s_hm_wcap) {
            for (v = 0; v < vin_n; v++) {
                const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
                const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
                int row = (int)(bw[0] + 96.5f), j;
                float o[3];
                if (row < 0 || row > 4 * DC_NB - 1) {
                    s_hm_wv[v] = 0;
                    continue;
                }
                s_hm_wv[v] = 1;
                for (j = 0; j < 3; j++)
                    o[j] = c[row + j][0] * p[0] + c[row + j][1] * p[1] + c[row + j][2] * p[2] + c[row + j][3];
                for (j = 0; j < 3; j++)
                    s_hm_wp[(size_t)v * 3 + (size_t)j] = A[j * 4] * o[0] + A[j * 4 + 1] * o[1] + A[j * 4 + 2] * o[2] + A[j * 4 + 3];
            }
        } else
            s_hp_n = s_hp_n;                           /* no memory for the positions: the pending hits just age out */
    }
    for (i = 0; vin_n <= s_hm_wcap && i < s_hp_n; i++) {
        HolePend *hp = &s_hp[i];
        int got = 0;
        if (hp->hasray) {                               /* the triangle the player aimed at: the ray eye -> hit point against this body's triangles */
            float d[3], o[3], L = 0.0f, bs = 0.95f < hp->score ? 0.95f : hp->score, bu = 0.0f, bv = 0.0f;
            uint32_t t3, bt = 0;
            for (k = 0; k < 3; k++) { d[k] = hp->w[k] - hp->eye[k]; L += d[k] * d[k]; }
            L = sqrtf(L);
            for (k = 0; k < 3; k++) { d[k] /= L; o[k] = hp->w[k] - d[k] * 0.6f; }
            for (t3 = 0; t3 + 2 < gi_n; t3 += 3) {
                uint32_t a = gi[t3], b = gi[t3 + 1], cc = gi[t3 + 2];
                float tt, uu, vv;
                if (a >= vin_n || b >= vin_n || cc >= vin_n || !s_hm_wv[a] || !s_hm_wv[b] || !s_hm_wv[cc])
                    continue;
                if (hm_ray_tri(o, d, s_hm_wp + (size_t)a * 3, s_hm_wp + (size_t)b * 3, s_hm_wp + (size_t)cc * 3, &tt, &uu, &vv) && tt > 0.15f && tt < bs) {   /* the first surface the eye sees, from 45 cm before the hit point to 35 cm beyond it */
                    bs = tt;
                    bt = t3; bu = uu; bv = vv;
                    got = 1;
                }
            }
            if (got) {
                const float *pa = pg->vin[(size_t)gi[bt] * nuse + pg->slot[0]], *pb = pg->vin[(size_t)gi[bt + 1] * nuse + pg->slot[0]], *pc = pg->vin[(size_t)gi[bt + 2] * nuse + pg->slot[0]];
                const float *na = pg->vin[(size_t)gi[bt] * nuse + pg->slot[3]], *nb = pg->vin[(size_t)gi[bt + 1] * nuse + pg->slot[3]], *nc = pg->vin[(size_t)gi[bt + 2] * nuse + pg->slot[3]];
                float w0 = 1.0f - bu - bv, dom = w0, nl;
                int di = 0;
                HoleMk *cm = &hp->c;
                if (bu > dom) { dom = bu; di = 1; }
                if (bv > dom) { dom = bv; di = 2; }
                memset(cm, 0, sizeof *cm);
                for (k = 0; k < 3; k++) {
                    cm->p[k] = pa[k] * w0 + pb[k] * bu + pc[k] * bv;
                    cm->n[k] = na[k] * w0 + nb[k] * bu + nc[k] * bv;
                    cm->apos[k] = A[k * 4 + 3];
                }
                nl = sqrtf(cm->n[0] * cm->n[0] + cm->n[1] * cm->n[1] + cm->n[2] * cm->n[2]);
                if (nl > 1e-4f) {
                    cm->n[0] /= nl; cm->n[1] /= nl; cm->n[2] /= nl;
                    cm->hash = hash;
                    cm->bone = pg->vin[(size_t)gi[bt + (uint32_t)di] * nuse + pg->slot[4]][0];
                    cm->size = hp->size;
                    cm->lift = HM_LIFT;
                    cm->rot = 6.2831853f * (0.5f + 0.5f * dc_noise((uint32_t)(hp->t_ns >> 12), bt));
                    hole_surface(cm, pg, vin_n, gi, gi_n);
                    hp->score = bs;
                    hp->have = 1;
                }
            }
        }
        if (!got && (!hp->have || hp->score > 1.0f)) {   /* no ray (or it missed this body): the body's vertex nearest the hit point */
            float best = 0.22f * 0.22f;
            int bv = -1;
            for (v = 0; v < vin_n; v++) {
                float d2 = 0.0f;
                if (!s_hm_wv[v])
                    continue;
                for (k = 0; k < 3; k++)
                    d2 += (s_hm_wp[(size_t)v * 3 + (size_t)k] - hp->w[k]) * (s_hm_wp[(size_t)v * 3 + (size_t)k] - hp->w[k]);
                if (d2 < best) { best = d2; bv = (int)v; }
            }
            if (bv >= 0 && 1.0f + sqrtf(best) < hp->score) {
                const float *p = pg->vin[(size_t)bv * nuse + pg->slot[0]];
                const float *nn = pg->vin[(size_t)bv * nuse + pg->slot[3]];
                const float *bw = pg->vin[(size_t)bv * nuse + pg->slot[4]];
                float nl = sqrtf(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                if (nl > 1e-4f) {
                    HoleMk *cm = &hp->c;
                    memset(cm, 0, sizeof *cm);
                    cm->hash = hash; cm->bone = bw[0];
                    for (k = 0; k < 3; k++) { cm->p[k] = p[k]; cm->n[k] = nn[k] / nl; cm->apos[k] = A[k * 4 + 3]; }
                    cm->size = hp->size;
                    cm->lift = HM_LIFT;
                    cm->rot = 6.2831853f * (0.5f + 0.5f * dc_noise((uint32_t)(hp->t_ns >> 12), (uint32_t)bv));
                    hole_surface(cm, pg, vin_n, gi, gi_n);
                    hp->score = 1.0f + sqrtf(best);
                    hp->have = 1;
                }
            }
        }
    }
    for (i = 0; i < s_hp_n; ) {                 /* a hit that has been looked at for 70 ms is placed; one nothing matched in 300 ms is dropped */
        HolePend *hp = &s_hp[i];
        uint64_t age = now - hp->t_ns;
        if ((hp->have && age > 70000000ull) || age > 300000000ull) {
            if (hp->have) {
                HoleMk *m = &s_hm[s_hm_cnt++ % HM_MAX];
                *m = hp->c;
                m->on = 1;
                m->seen_ns = now;
                m->bleed_ns = hp->dead && hole_spurt_on() ? now : 0;
                m->next_ns = 0;
                if (m->bleed_ns) fprintf(stderr, "[SPURT] mark %d is on a dead body: it spurts\n", s_hm_cnt);
                fprintf(stderr, "[HOLE] mark %d: batch %016llX, %s, %.3f m from the hit point, bone value %.0f\n", s_hm_cnt, (unsigned long long)m->hash,
                        hp->score < 1.0f ? "on the aimed triangle (ray from the eye)" : "nearest vertex (no ray)", (double)(hp->score < 1.0f ? fabsf(hp->score - 0.6f) : hp->score - 1.0f), (double)m->bone);
            }
            s_hp[i] = s_hp[--s_hp_n];
            continue;
        }
        i++;
    }
    for (i = 0; i < HM_MAX; i++) {
        HoleMk *m = &s_hm[i];
        float dx, dy, dz;
        if (!m->on || m->hash != hash)
            continue;
        dx = A[3] - m->apos[0]; dy = A[7] - m->apos[1]; dz = A[11] - m->apos[2];
        if (dx * dx + dy * dy + dz * dz > 0.35f * 0.35f)
            continue;
        m->apos[0] = A[3]; m->apos[1] = A[7]; m->apos[2] = A[11];
        m->seen_ns = now;
        if (m->bleed_ns && nsp < 4 && hole_spurt_at(m, c, A, now, &sp[nsp]))
            nsp++;
        if (nq < HM_PER)
            s_hm_q[nq++] = *m;
    }
    s_hm_live = (s_hp_n || s_hm_cnt) ? 1 : 0;
    ReleaseSRWLockExclusive(&s_hm_lock);
    s_hm_nq = nq;
    for (i = 0; i < nsp; i++) {                   /* outside the lock: the puffs have their own */
        if (sp[i].first)
            blood_puff_jet(sp[i].p, sp[i].d, 0.8f, 4);
        blood_puff_stream(sp[i].p, sp[i].d, sp[i].press, 0.8f);
    }
}

/* after the soldier batch: this draw's marks (each point on the surface, skinned to its own bone) */
static void hole_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    static float vb[HM_PER * HM_NV * 5 * 4];
    static uint32_t ci[HM_PER * HM_NI];
    Nv2aGpuState s2;
    Nv2aGpuProgram g2;
    int m, nv = 0, ni = 0, k, j, r;
    if (!s_hm_nq || pg->nused != 5u || !hole_tex_get()) {
        s_hm_nq = 0;
        return;
    }
    for (m = 0; m < s_hm_nq && m < HM_PER; m++) {
        const HoleMk *mk = &s_hm_q[m];
        int base = nv;
        for (j = 0; j < HM_NV; j++) {
            const HmV *hv = &mk->v[j];
            float *q = vb + (size_t)nv * 20, *pp, *uv, *cc, *nn, *bb;
            int ring = j ? (j - 1) / 12 + 1 : 0, jj = j ? (j - 1) % 12 : 0;
            float an = mk->rot + 0.5235988f * (float)jj, rad = (float)ring / 3.0f;
            for (k = 0; k < 20; k++)
                q[k] = (k & 3) == 3 ? 1.0f : 0.0f;
            pp = q + (size_t)pg->slot[0] * 4; uv = q + (size_t)pg->slot[1] * 4; cc = q + (size_t)pg->slot[2] * 4;
            nn = q + (size_t)pg->slot[3] * 4; bb = q + (size_t)pg->slot[4] * 4;
            for (k = 0; k < 3; k++) {
                pp[k] = hv->p[k] + hv->n[k] * (mk->lift > 0.0f ? mk->lift : HM_LIFT);
                nn[k] = hv->n[k];
            }
            uv[0] = 0.5f + 0.5f * rad * cosf(an); uv[1] = 0.5f + 0.5f * rad * sinf(an);
            cc[0] = cc[1] = cc[2] = 0.498f;
            bb[0] = hv->bone; bb[1] = 0.0f; bb[2] = 0.0f;
            nv++;
        }
        for (j = 0; j < 12; j++) {                              /* the centre fan */
            uint32_t a = (uint32_t)(base + 1 + j), b = (uint32_t)(base + 1 + (j + 1) % 12);
            ci[ni++] = (uint32_t)base; ci[ni++] = a; ci[ni++] = b;
            ci[ni++] = (uint32_t)base; ci[ni++] = b; ci[ni++] = a;
        }
        for (r = 0; r < 2; r++)                                 /* the strips between ring r+1 and r+2 */
            for (j = 0; j < 12; j++) {
                uint32_t a = (uint32_t)(base + 1 + r * 12 + j), b = (uint32_t)(base + 1 + r * 12 + (j + 1) % 12);
                uint32_t cq = (uint32_t)(base + 1 + (r + 1) * 12 + j), d = (uint32_t)(base + 1 + (r + 1) * 12 + (j + 1) % 12);
                ci[ni++] = a; ci[ni++] = b; ci[ni++] = cq;
                ci[ni++] = a; ci[ni++] = cq; ci[ni++] = b;
                ci[ni++] = b; ci[ni++] = d; ci[ni++] = cq;
                ci[ni++] = b; ci[ni++] = cq; ci[ni++] = d;
            }
    }
    s_hm_nq = 0;
    if (!ni)
        return;
    s2 = *st;
    g2 = *pg;
    s2.tex[0].valid = 1;
    s2.tex[0].slot = HM_TEX_SLOT;
    s2.tex[0].version = 1;
    s2.tex[0].argb = s_hm_px;
    s2.tex[0].levels = s_hm_nl;
    s2.tex[0].lv_off = s_hm_off;
    s2.tex[0].lv_w = s_hm_w;
    s2.tex[0].lv_h = s_hm_h;
    s2.tex[0].from_surface = 0;
    s2.tex[0].force_alpha = 0;
    s2.rs.blend_enable = 1;
    s2.rs.blend_src = 0x302;
    s2.rs.blend_dst = 0x303;
    s2.rs.blend_eq = 0x8006;
    s2.rs.depth_write = 0;
    s2.alpha_test = 0;
    s2.rs.alpha_test_enable = 0;
    g2.vin = (const float (*)[4])vb;
    nv2a_gpu_draw_program(&s2, &g2, (uint32_t)nv, ci, (uint32_t)ni);
}
