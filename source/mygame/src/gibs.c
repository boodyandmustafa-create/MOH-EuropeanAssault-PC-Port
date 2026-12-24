/*
 * gibs.c -- a blast right beside an enemy takes him apart completely (compiled as part of game_patches.c, after blood_stain.c and
 * before blast_gore.c).
 *
 * blast_gore.c calls gib_body() for a soldier the blast killed from under 45 % of its radius. His body is not drawn any more
 * (nv2a_pb_exec.c, GIBS hide) and meat chunks, bone ends, cloth scraps and his helmet fly out of where he stood, bounce off the
 * floor and the walls, roll, come to rest and STAY, like corpses (oldest shrink away past about six bodies).
 *
 * The flight is the one of the preview the player approved: 28 pieces + 34 bits + helmet, force 1.0, up 1.5, push away from the
 * blast 0.45, blood 1.9. The shapes are the four looks of the second preview he picked ALL of (glossy wedges, torn fibres, dark
 * clots with bone, skin and cloth mix), mixed evenly in every body, each piece 0.60 to 1.35 of its class size. Physics runs on the game thread (the world rays are guest code); the renderer
 * (nv2a_gib.inc) takes a locked copy through gib_collect(). World: metres, z up. F1 row "Gibs" (needs Dismemberment).
 * Log lines [GIBS].
 */
#include <math.h>

#define GB_M9 41
#define GB_NSHAPES 64
#define GB_MAXV    770000
#define GB_VF      5            /* floats a vertex: pos 3, material, look (the colours are made in the pixel shader) */
#define GB_IF      16           /* floats an instance: 3 rows of the chunk -> view matrix (xyz = rotation * size, w = place), params */
#define GB_HULL    200
#define GB_MAX     448          /* chunks in the world */
#define GB_SOFT    378          /* six bodies of 63 */
#define GB_PER     63
#define GB_BODIES  128          /* bodies that stay hidden */
#define GB_STQ     640

enum { GK_BIG, GK_MID, GK_SMALL, GK_BIT, GK_STRIP, GK_BONE, GK_CLOTH, GK_HELMET };
#define GB_BITS0   32           /* first shape of the bits */
#define GB_HELM    40
static const float k_gb_rad[8][2] = { { 0.100f, 0.125f }, { 0.066f, 0.090f }, { 0.040f, 0.058f }, { 0.018f, 0.028f },
                                      { 0.066f, 0.090f }, { 0.066f, 0.090f }, { 0.066f, 0.090f }, { 0.14f, 0.14f } };

static float s_gb_vtx[GB_MAXV * GB_VF];
static int s_gb_nvtx, s_gb_first[GB_NSHAPES], s_gb_count[GB_NSHAPES], s_gb_nhull[GB_NSHAPES];
static float s_gb_hull[GB_NSHAPES][GB_HULL][3];
static int s_gb_built;

typedef struct {
    int on, shape, kind, rest, probed;
    unsigned seq;
    float p[3], v[3], w[3], R[9];       /* R row-major: world = R * local */
    float r, size, fz, gt, drag, fade;  /* fade 0 = stays; > 0 = seconds left of the shrinking away */
    float chk[3], fp[2];                /* last point a segment ray started from; where the floor was last probed */
    float fz0, tr[2], drip;             /* the floor he stood on; last smear of its slide; time to the next drop in flight */
    float sf; int pool;                 /* its size factor (0.60..1.35); GIB POOL: 1 = a small pool is due once it lies still, 0 = none or done */
    int checked, nst, bud;              /* the floor under its resting place was verified; marks it has left; its body's budget */
} GbChunk;
static GbChunk s_gbc[GB_MAX];
static unsigned s_gb_seq;
static int s_gb_rr;
static volatile LONG s_gb_live;
static SRWLOCK s_gb_lock = SRWLOCK_INIT;

static struct { uint32_t obj; int on; } s_gbb[GB_BODIES];
static int s_gbb_next;

static struct { float p[3], d[3], mult; int wall, kind; } s_gbs[GB_STQ];
static int s_gbs_r, s_gbs_w;

extern void nv2a_gib_set(int id, float x, float y, float z);
extern void nv2a_gib_drop(int id);
extern void nv2a_gib_clear(void);
extern void nv2a_sol_begin(void);
extern void nv2a_sol_add(uint32_t obj, float x, float y, float z, int alive, int lod, float fade);
extern void nv2a_sol_end(void);
extern void nv2a_sol_forget(uint32_t obj);
extern int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv);

static int s_gibs_on = -1;
int game_gibs_get(void)
{
    if (s_gibs_on < 0) {
        const char *e = getenv("RECOMP_GIBS");
        s_gibs_on = !(e && e[0] == '0');
    }
    return s_gibs_on;
}

void game_gib_clear(void)
{
    AcquireSRWLockExclusive(&s_gb_lock);
    memset(s_gbc, 0, sizeof s_gbc);
    s_gb_live = 0;
    ReleaseSRWLockExclusive(&s_gb_lock);
    memset(s_gbb, 0, sizeof s_gbb);
    s_gbb_next = 0;
    s_gbs_r = s_gbs_w = 0;
    nv2a_gib_clear();
}

void game_gibs_set(int on)
{
    game_gibs_get();
    s_gibs_on = on ? 1 : 0;
    if (!on)
        game_gib_clear();                               /* the bodies come back */
}

/* The renderer takes a snapshot, never reading guest objects on its thread. */
static volatile LONG m9_count;
#define GROUND_MAX 128
static float m9_world[GROUND_MAX][3];
static char ground_names[GB_NSHAPES][24];
static uint32_t ground_ids[GB_NSHAPES];
static int ground_shape[GROUND_MAX];
static uint32_t ground_id(const char *name)
{
    char stem[48];
    int mp = !_stricmp(name,"Sten") || !_stricmp(name,"MP28") || !_stricmp(name,"MNVP");
    if (!_stricmp(name,"M1Bazooka")) name = "M1bazooka";
    if (!_stricmp(name,"M9Bazooka")) name = "M9bazooka";
    if (!_stricmp(name,"enfieldScoped")) name = "EnfieldScoped";
    snprintf(stem, sizeof stem, "%sPlayer%s", mp ? "MP" : "", name);
    return ed_kind_hash(stem);
}
static int ground_lookup(uint32_t kind)
{
    if (kind == 0xABBE9B2Fu) kind = 0x186991D7u;
    for (int sh = GB_M9; sh < GB_NSHAPES; sh++)
        if (kind && ground_ids[sh] == kind && s_gb_count[sh]) return sh;
    return -1;
}
extern int game_ground_mesh(uint32_t obj);              /* ground_weapon.c */
void m9_ground_tick(void)
{
    float p[GROUND_MAX][3];
    int shape[GROUND_MAX];
    int count = 0;
    if (!s_gb_count[GB_M9])
        return;
    if (ed_mp_bazooka_test() && ed_all_weapons() && pickup_count) {
        /* sub_374C0 resolves the same list for sub_120210. The copied
         * record starts at +8, with the weapon definition at +12. */
        uint32_t node = MEM32(0x3A052C);
        for (unsigned step = 0; step < 512 && ed_ptr(node) && node <= 0x83ffff80u &&
             count < GROUND_MAX; step++, node = MEM32(node + 0x78)) {
            uint32_t obj = MEM32(node), kind = MEM32(node + 12);
            int sh = ground_lookup(kind);
            if (sh < 0 || !ed_ptr(obj) || obj > 0x83fffe00u || MEM32(obj) != 0x317248u) continue;
            unsigned j = 0;
            while (j < pickup_count && pickup_objects[j] != obj) j++;
            if (j == pickup_count || pickup_ground_kind[j] != kind) continue;
            float z = ed_f(obj + 0x68);
            if (!(z > -5000 && z < 5000)) continue;
            /* Keep native positions for aiming, without a second mesh or glow (when the game has its mesh here). */
            shape[count] = ed_native_weapon(kind) && game_ground_mesh(obj) ? -1 : sh;
            p[count][0] = ed_f(obj + 0x60);
            p[count][1] = ed_f(obj + 0x64);
            p[count][2] = z - 0.04f;
            count++;
        }
    } else if (ed_mp_bazooka_test() && !ed_all_weapons() && s_ed_apply) {
        for (int i = 0; i < s_ed_npp; i++) {
            if (strcmp(s_ed_pp[i].path, ed_mp_bazooka_path) || !ed_prop_obj_ok(i)) continue;
            shape[count] = GB_M9;
            uint32_t obj = s_ed_pp_obj[i];
            for (int j = 0; j < 3; j++)
                p[count][j] = ed_f(obj + 0x60 + 4*j);
            p[count][2] -= 0.04f;
            count++;
        }
    }
    if (!count && !m9_count)
        return;
    AcquireSRWLockExclusive(&s_gb_lock);
    if (count != m9_count)
        fprintf(stderr, "[M9] active ground meshes %d\n", count);
    memcpy(m9_world, p, count * sizeof p[0]);
    memcpy(ground_shape, shape, count * sizeof shape[0]);
    m9_count = count;
    ReleaseSRWLockExclusive(&s_gb_lock);
}
int gib_any(void) { return s_gb_live > 0 || m9_count > 0; }

/* Only break ties between two otherwise eligible weapon interactions.
 * Both the prompt and the action use sub_EE880. Its targets may be above
 * the floor, so compare the actual mesh centres in the rendered view. */
int ground_prefer(uint32_t candidate, uint32_t current)
{
    if (!m9_count || !ed_all_weapons() || !ed_mp_bazooka_test() ||
        MEM32(candidate+8) != 9 || MEM32(current+8) != 9 ||
        game_freecam_active() || game_split_mode()) return -1;
    float rot[9], t[3], eye[3], th, tv, score[2];
    if (!blood_puff_cam_get(rot, t, eye, &th, &tv)) return -1;
    for (int k=0; k<2; k++) {
        uint32_t at = (k ? current : candidate) + 0xB0;
        float x = ed_f(at), y = ed_f(at+4), best = 0.04f;
        int index = -1;
        for (int i=0; i<m9_count; i++) {
            float dx = m9_world[i][0]-x, dy = m9_world[i][1]-y;
            float d = dx*dx + dy*dy;
            if (d < best && fabsf(m9_world[i][2]-ed_f(at+8)) < 1.2f) {
                index=i;
                best=d;
            }
        }
        if (index < 0) return -1;
        const float *p = m9_world[index];
        float dx=p[0]-eye[0], dy=p[1]-eye[1], dz=p[2]+0.04f-eye[2];
        float len=sqrtf(dx*dx + dy*dy + dz*dz);
        if (!(len > 0.01f)) return -1;
        score[k]=(dx*rot[2]+dy*rot[5]+dz*rot[8])/len;
    }
    if (fabsf(score[0]-score[1]) < 0.0001f) return -1;
    return score[0] > score[1];
}

int ground_swap_ok(uint32_t node, uint32_t obj, uint32_t kind)
{
    static DWORD stamp;
    static unsigned action;
    if (!ed_all_weapons() || !ed_mp_bazooka_test() || game_split_mode()) return 1;
    if (MEM32(node) != obj || MEM32(node+12) != kind) return 0;
    DWORD now = GetTickCount();
    unsigned press = g_recomp_a_press;
    if (stamp && action == press && now-stamp < 200) return 0;
    stamp=now;
    action=press;
    fprintf(stderr, "[GROUND] take %08X object %08X action %u\n", kind, obj, action);
    return 1;
}

static int gib_is_gibbed(uint32_t v)
{
    int i;
    for (i = 0; i < GB_BODIES; i++)
        if (s_gbb[i].on && s_gbb[i].obj == v)
            return 1;
    return 0;
}

/* ---- the shapes: the preview's mesh maker (a lumpy ball cut by random planes), built once with a fixed seed ---- */
static unsigned s_gb_rs = 0x51F2A7C3u;
static float gb_mr(float a, float b)
{
    s_gb_rs ^= s_gb_rs << 13; s_gb_rs ^= s_gb_rs >> 17; s_gb_rs ^= s_gb_rs << 5;
    return a + (b - a) * (float)(s_gb_rs & 0xFFFFFFu) / 16777216.0f;
}
static void gb_norm(float v[3])
{
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l < 1e-9f) { v[0] = 0.0f; v[1] = 1.0f; v[2] = 0.0f; return; }
    v[0] /= l; v[1] /= l; v[2] /= l;
}
static void gb_rdir(float v[3])
{
    float z = gb_mr(-1.0f, 1.0f), a = gb_mr(0.0f, 6.2831853f), r = sqrtf(1.0f - z * z);
    v[0] = r * cosf(a); v[1] = z; v[2] = r * sinf(a);
}

static float s_ico_v[642][3];
static int s_ico_f[1280][3], s_ico_nv, s_ico_nf;
static void gb_ico(int level)
{
    static const float V[12][3] = { { -1, 1.618034f, 0 }, { 1, 1.618034f, 0 }, { -1, -1.618034f, 0 }, { 1, -1.618034f, 0 }, { 0, -1, 1.618034f }, { 0, 1, 1.618034f },
                                    { 0, -1, -1.618034f }, { 0, 1, -1.618034f }, { 1.618034f, 0, -1 }, { 1.618034f, 0, 1 }, { -1.618034f, 0, -1 }, { -1.618034f, 0, 1 } };
    static const int F[20][3] = { { 0, 11, 5 }, { 0, 5, 1 }, { 0, 1, 7 }, { 0, 7, 10 }, { 0, 10, 11 }, { 1, 5, 9 }, { 5, 11, 4 }, { 11, 10, 2 }, { 10, 7, 6 }, { 7, 1, 8 },
                                  { 3, 9, 4 }, { 3, 4, 2 }, { 3, 2, 6 }, { 3, 6, 8 }, { 3, 8, 9 }, { 4, 9, 5 }, { 2, 4, 11 }, { 6, 2, 10 }, { 8, 6, 7 }, { 9, 8, 1 } };
    static int mid[642][642], N[1280][3];
    int i, l, k;
    for (i = 0; i < 12; i++) { memcpy(s_ico_v[i], V[i], sizeof V[i]); gb_norm(s_ico_v[i]); }
    memcpy(s_ico_f, F, sizeof F);
    s_ico_nv = 12; s_ico_nf = 20;
    for (l = 0; l < level; l++) {
        int nn = 0;
        memset(mid, 0, sizeof mid);
        for (i = 0; i < s_ico_nf; i++) {
            int a = s_ico_f[i][0], b = s_ico_f[i][1], c = s_ico_f[i][2], m[3], e;
            for (e = 0; e < 3; e++) {
                int x = e == 0 ? a : e == 1 ? b : c, y = e == 0 ? b : e == 1 ? c : a, lo = x < y ? x : y, hi = x < y ? y : x;
                if (!mid[lo][hi]) {
                    for (k = 0; k < 3; k++) s_ico_v[s_ico_nv][k] = s_ico_v[x][k] + s_ico_v[y][k];
                    gb_norm(s_ico_v[s_ico_nv]);
                    mid[lo][hi] = ++s_ico_nv;                  /* index + 1 */
                }
                m[e] = mid[lo][hi] - 1;
            }
            N[nn][0] = a; N[nn][1] = m[0]; N[nn][2] = m[2]; nn++;
            N[nn][0] = b; N[nn][1] = m[1]; N[nn][2] = m[0]; nn++;
            N[nn][0] = c; N[nn][1] = m[2]; N[nn][2] = m[1]; nn++;
            N[nn][0] = m[0]; N[nn][1] = m[1]; N[nn][2] = m[2]; nn++;
        }
        memcpy(s_ico_f, N, (size_t)nn * sizeof N[0]);
        s_ico_nf = nn;
    }
}

enum { GM_MEAT, GM_BONE, GM_SKIN, GM_CLOTH, GM_HELMET };

/* one triangle (preview space, y up) into shape sh (z up: y and z change places) */
static void gb_tri(int sh, const float *a, const float *b, const float *c, int mat, int look)
{
    const float *p[3];
    int i;
    if (s_gb_nvtx + 3 > GB_MAXV)
        return;
    p[0] = a; p[1] = b; p[2] = c;
    for (i = 0; i < 3; i++) {
        float *o = s_gb_vtx + (size_t)s_gb_nvtx * GB_VF;
        o[0] = p[i][0]; o[1] = p[i][2]; o[2] = p[i][1];
        o[3] = (float)mat; o[4] = (float)look;
        s_gb_nvtx++;
        s_gb_count[sh]++;
    }
}
static void gb_hull_add(int sh, const float *p)          /* preview space in, z up stored: the points the floor contact uses */
{
    int n = s_gb_nhull[sh];
    if (n >= GB_HULL)
        return;
    s_gb_hull[sh][n][0] = p[0]; s_gb_hull[sh][n][1] = p[2]; s_gb_hull[sh][n][2] = p[1];
    s_gb_nhull[sh] = n + 1;
}

/* a bone end sticking out of a chunk */
static void gb_bone(int sh, int look)
{
    float ax[3], a[3], b[3], r0[8][3], r1[8][3], tip[3];
    int i, j, k;
    ax[0] = 1.0f; ax[1] = gb_mr(-0.3f, 0.5f); ax[2] = gb_mr(-0.5f, 0.5f);
    gb_norm(ax);
    a[0] = -ax[2]; a[1] = 0.0f; a[2] = ax[0];
    gb_norm(a);
    b[0] = ax[1] * a[2] - ax[2] * a[1]; b[1] = ax[2] * a[0] - ax[0] * a[2]; b[2] = ax[0] * a[1] - ax[1] * a[0];
    for (j = 0; j < 8; j++) {
        float g = (float)j / 8.0f * 6.283f;
        for (k = 0; k < 3; k++) {
            r0[j][k] = ax[k] * 0.5f + a[k] * cosf(g) * 0.2f + b[k] * sinf(g) * 0.2f;
            r1[j][k] = ax[k] * 1.85f + a[k] * cosf(g) * 0.12f + b[k] * sinf(g) * 0.12f;
        }
        gb_hull_add(sh, r1[j]);
    }
    for (k = 0; k < 3; k++) tip[k] = ax[k] * 2.2f;
    tip[1] += 0.08f;
    gb_hull_add(sh, tip);
    for (i = 0; i < 8; i++) {
        j = (i + 1) % 8;
        gb_tri(sh, r0[i], r1[i], r0[j], GM_BONE, look);
        gb_tri(sh, r0[j], r1[i], r1[j], GM_BONE, look);
        gb_tri(sh, r1[i], tip, r1[j], GM_BONE, look);
    }
}

typedef struct { float sx, sy, sz; int planes; float dmin, dmax, amp, taper; int skin, bone; } GbForm;

static void gb_form(int look, int i, GbForm *f)
{
    memset(f, 0, sizeof *f);
    if (look == 0) {                                    /* sharp glossy wedges */
        int shard = i % 3 == 2;
        f->sx = shard ? 1.7f : 1.25f; f->sy = shard ? 0.55f : 0.68f; f->sz = shard ? 0.62f : 0.95f;
        f->planes = shard ? 6 : 9; f->dmin = 0.42f; f->dmax = 0.72f; f->amp = 0.14f; f->taper = shard ? 0.75f : 0.25f;
    } else if (look == 1) {                             /* torn, fibrous */
        int strip = i % 3 == 2;
        f->sx = strip ? 2.2f : 1.35f; f->sy = strip ? 0.3f : 0.6f; f->sz = strip ? 0.52f : 0.9f;
        f->planes = 3; f->dmin = 0.55f; f->dmax = 0.8f; f->amp = 0.36f; f->taper = strip ? 0.4f : 0.0f;
    } else if (look == 2) {                             /* dark, clotted, some with bone */
        f->sx = 1.15f; f->sy = 0.72f; f->sz = 0.95f;
        f->planes = 2; f->dmin = 0.55f; f->dmax = 0.75f; f->amp = 0.3f; f->bone = i % 3 == 0;
    } else {                                            /* skin, cloth and meat */
        int strip = i % 4 == 2;
        f->sx = strip ? 2.0f : 1.3f; f->sy = strip ? 0.34f : 0.62f; f->sz = strip ? 0.55f : 0.92f;
        f->planes = i % 2 ? 7 : 3; f->dmin = 0.48f; f->dmax = 0.76f; f->amp = 0.22f; f->taper = i % 4 == 1 ? 0.6f : 0.0f;
        f->skin = 1; f->bone = i == 5;
    }
}

static void gb_shape(int sh, int look, int level, const GbForm *fm)
{
    static float V[642][3];
    float lob[22][5], cutp[9][4], sk[3];
    int i, j, k, skm;
    gb_ico(level);
    for (i = 0; i < 22; i++) {
        gb_rdir(lob[i]);
        lob[i][3] = gb_mr(-1.0f, 1.0f) * fm->amp * (i < 6 ? 1.4f : 0.7f);
        lob[i][4] = i < 6 ? 3.0f : 14.0f;
    }
    for (i = 0; i < fm->planes; i++) {
        gb_rdir(cutp[i]);
        cutp[i][3] = gb_mr(fm->dmin, fm->dmax);
    }
    for (i = 0; i < s_ico_nv; i++) {
        float r = 1.0f + gb_mr(-0.12f, 0.12f) * fm->amp, t;
        for (j = 0; j < 22; j++) {
            float d = s_ico_v[i][0] * lob[j][0] + s_ico_v[i][1] * lob[j][1] + s_ico_v[i][2] * lob[j][2];
            if (d > 0.0f) r += lob[j][3] * powf(d, lob[j][4]);
        }
        for (k = 0; k < 3; k++) V[i][k] = s_ico_v[i][k] * r;
        for (j = 0; j < fm->planes; j++) {
            float e = V[i][0] * cutp[j][0] + V[i][1] * cutp[j][1] + V[i][2] * cutp[j][2] - cutp[j][3];
            if (e > 0.0f)
                for (k = 0; k < 3; k++) V[i][k] -= cutp[j][k] * e;
        }
        t = V[i][0] * 0.75f + 0.15f;
        t = 1.0f - fm->taper * (t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t);
        V[i][0] *= fm->sx; V[i][1] *= fm->sy * t; V[i][2] *= fm->sz * t;
        if (level < 3 || !(i & 3))
            gb_hull_add(sh, V[i]);
    }
    gb_rdir(sk);
    skm = gb_mr(0, 1) < 0.5f ? GM_SKIN : GM_CLOTH;
    for (i = 0; i < s_ico_nf; i++) {
        const int *f = s_ico_f[i];
        float u[3];
        for (k = 0; k < 3; k++) u[k] = s_ico_v[f[0]][k] + s_ico_v[f[1]][k] + s_ico_v[f[2]][k];
        gb_norm(u);
        gb_tri(sh, V[f[0]], V[f[1]], V[f[2]], fm->skin && u[0] * sk[0] + u[1] * sk[1] + u[2] * sk[2] > 0.42f ? skm : GM_MEAT, look);
    }
    if (fm->bone && level >= 3)
        gb_bone(sh, look);
}

static void gb_helmet(int sh)
{
    static const float ring[4][2] = { { 0.0f, 1.06f }, { 0.02f, 0.98f }, { 0.07f, 0.9f }, { 0.115f, 0.62f } };
    float V[49][3];
    int i, k;
    for (k = 0; k < 4; k++)
        for (i = 0; i < 12; i++) {
            float a = (float)i / 12.0f * 6.283f;
            V[k * 12 + i][0] = cosf(a) * 0.17f * ring[k][1]; V[k * 12 + i][1] = ring[k][0] - 0.04f; V[k * 12 + i][2] = sinf(a) * 0.17f * ring[k][1] * 1.1f;
        }
    V[48][0] = 0.0f; V[48][1] = 0.098f; V[48][2] = 0.0f;
    for (i = 0; i < 49; i++) gb_hull_add(sh, V[i]);
    for (k = 0; k < 3; k++)
        for (i = 0; i < 12; i++) {
            int a0 = k * 12 + i, a1 = k * 12 + (i + 1) % 12;
            gb_tri(sh, V[a0], V[a0 + 12], V[a1], GM_HELMET, 0);
            gb_tri(sh, V[a1], V[a0 + 12], V[a1 + 12], GM_HELMET, 0);
        }
    for (i = 0; i < 12; i++)
        gb_tri(sh, V[36 + i], V[48], V[36 + (i + 1) % 12], GM_HELMET, 0);
}

static void gb_build(void)
{
    int sh;
    GbForm f;
    if (s_gb_built)
        return;
    for (sh = 0; sh < GB_M9; sh++) {
        s_gb_first[sh] = s_gb_nvtx;
        if (sh < GB_BITS0) {
            gb_form(sh / 8, sh % 8, &f);
            gb_shape(sh, sh / 8, 3, &f);
        } else if (sh < GB_HELM) {
            gb_form((sh - GB_BITS0) / 2, (sh - GB_BITS0) % 2, &f);
            gb_shape(sh, (sh - GB_BITS0) / 2, 1, &f);
        } else
            gb_helmet(sh);
    }
    if (getenv("RECOMP_MP_BAZOOKA_TEST")) {
        FILE *mesh = fopen("mods\\recomp\\levelpatch\\m9_ground.bin", "rb");
        s_gb_first[GB_M9] = s_gb_nvtx;
        if (mesh && s_gb_nvtx + 22800 <= GB_MAXV &&
            fread(s_gb_vtx + s_gb_nvtx * GB_VF, GB_VF * sizeof(float), 22800, mesh) == 22800) {
            s_gb_nvtx += 22800;
            s_gb_count[GB_M9] = 22800;
            ground_ids[GB_M9] = 0x03157301u;
        }
        if (mesh) fclose(mesh);
        fprintf(stderr, "[M9] ground mesh vertices %d\n", s_gb_count[GB_M9]);
        if (ed_all_weapons()) {
            FILE *guns = fopen("mods\\recomp\\levelpatch\\weapon_ground.bin", "rb");
            int first = s_gb_nvtx;
            for (sh = GB_M9+1; guns && sh < GB_NSHAPES; sh++) {
                unsigned nv;
                if (fread(ground_names[sh], 1, 24, guns) != 24 || ground_names[sh][23] ||
                    fread(&nv, sizeof nv, 1, guns) != 1 || !nv || nv % 3 || nv > GB_MAXV-s_gb_nvtx ||
                    fread(s_gb_vtx+s_gb_nvtx*GB_VF, GB_VF*sizeof(float), nv, guns) != nv)
                    break;
                s_gb_first[sh] = s_gb_nvtx;
                ground_ids[sh] = ground_id(ground_names[sh]);
                s_gb_count[sh] = nv;
                s_gb_nvtx += nv;
            }
            if (guns) fclose(guns);
            /* Keep the stock fallback if the replacement is absent. */
            for (int slot=GB_M9+1; slot<GB_NSHAPES; ++slot) {
                int sten = !_stricmp(ground_names[slot],"Sten");
                int mosin = !_stricmp(ground_names[slot],"MNVP");
                if (!mosin && !sten && ground_ids[slot] != 0xD0CE0389u) continue;
                FILE *hd = fopen(mosin ? "mods\\recomp\\Mosin_V4\\ground.bin" : sten ? "mods\\recomp\\sten mk2\\ground.bin" : "mods\\recomp\\MP28_HD\\ground.bin", "rb");
                if (!hd) continue;
                fseek(hd, 0, SEEK_END);
                long bytes = ftell(hd);
                rewind(hd);
                if (bytes > 0 && bytes % 60 == 0 && bytes/20 <= GB_MAXV-s_gb_nvtx &&
                    fread(s_gb_vtx + s_gb_nvtx*GB_VF, 1, bytes, hd) == (size_t)bytes) {
                    s_gb_first[slot]=s_gb_nvtx;
                    s_gb_count[slot]=bytes/20;
                    s_gb_nvtx+=bytes/20;
                    fprintf(stderr,"[%s-HD] ground %ld triangles\n",mosin?"Mosin V4":sten?"Sten":"MP28",bytes/60);
                }
                fclose(hd);
            }
            fprintf(stderr, "[GROUND] loaded %d meshes, %d vertices\n", sh-GB_M9-1, s_gb_nvtx-first);
        }
    }
    s_gb_built = 1;
    fprintf(stderr, "[GIBS] %d shapes built, %d vertices\n", GB_NSHAPES, s_gb_nvtx);
}

/* the renderer (present side) takes the shapes once */
int gib_mesh(const float **verts, const int **first, const int **count)
{
    if (!s_gb_built)
        return 0;
    *verts = s_gb_vtx; *first = s_gb_first; *count = s_gb_count;
    return s_gb_nvtx;
}

/* every frame for the renderer: the chunks in front of the camera, grouped by shape (per[shape] = how many) */
/* the camera the last gib_collect put the pieces in (view space = p * rot + t): the renderer turns them back into world positions and
 * sends those through the game's own world transform of the frame (nv2a_gib.inc gib_snap) */
static float s_gc_rot[9], s_gc_t[3];
void gib_collect_cam(float rot[9], float t[3])
{
    memcpy(rot, s_gc_rot, sizeof s_gc_rot);
    memcpy(t, s_gc_t, sizeof s_gc_t);
}

int gib_collect(float *out, int max, int per[GB_NSHAPES], float tans[2], float up[3])
{
    float rot[9], t[3], eye[3], th, tv;
    int n = 0, sh, i, ax, j;
    memset(per, 0, GB_NSHAPES * sizeof per[0]);
    if (!gib_any() || !blood_puff_cam_get(rot, t, eye, &th, &tv))
        return 0;
    memcpy(s_gc_rot, rot, sizeof s_gc_rot);
    memcpy(s_gc_t, t, sizeof s_gc_t);
    tans[0] = th; tans[1] = tv;
    up[0] = rot[6]; up[1] = rot[7]; up[2] = rot[8];         /* world up, seen by the camera */
    AcquireSRWLockExclusive(&s_gb_lock);
    for (sh = 0; s_gb_live && sh < GB_M9; sh++)
        for (i = 0; i < GB_MAX && n < max; i++) {
            const GbChunk *m = &s_gbc[i];
            float *o, q[3], dx, dy, dz, d2, sc;
            if (!m->on || m->shape != sh)
                continue;
            for (ax = 0; ax < 3; ax++)
                q[ax] = m->p[0] * rot[ax] + m->p[1] * rot[3 + ax] + m->p[2] * rot[6 + ax] + t[ax];
            dx = m->p[0] - eye[0]; dy = m->p[1] - eye[1]; dz = m->p[2] - eye[2];
            d2 = dx * dx + dy * dy + dz * dz;
            if (q[2] < -0.4f || d2 > 3600.0f || (m->kind == GK_BIT && d2 > 625.0f) || fabsf(q[0]) > q[2] * th + 0.6f || fabsf(q[1]) > q[2] * tv + 0.6f)
                continue;
            sc = m->size;
            if (m->fade > 0.0f) sc *= m->fade > 1.0f ? 1.0f : m->fade;
            o = out + (size_t)n * GB_IF;
            for (ax = 0; ax < 3; ax++) {
                for (j = 0; j < 3; j++)
                    o[ax * 4 + j] = (rot[ax] * m->R[j] + rot[3 + ax] * m->R[3 + j] + rot[6 + ax] * m->R[6 + j]) * sc;
                o[ax * 4 + 3] = q[ax];
            }
            o[12] = fmodf((float)m->seq * 7.31f, 40.0f);                      /* its own grain */
            dz = m->p[2] - m->fz;
            o[13] = dz < -1.0f ? -1.0f : dz > 3.0f ? 3.0f : dz;              /* height over the floor: the contact shade */
            o[14] = o[15] = 0.0f;
            per[sh]++;
            n++;
        }
    for (sh = GB_M9; m9_count && sh < GB_NSHAPES; ++sh)
    for (i = 0; i < m9_count && n < max; ++i) {
        if (ground_shape[i] != sh) continue;
        const float *p = m9_world[i];
        float *o = out + (size_t)n * GB_IF;
        for (ax = 0; ax < 3; ax++) {
            for (j = 0; j < 3; j++)
                o[ax*4+j] = rot[3*j+ax];
            o[ax*4+3] = p[0]*rot[ax] + p[1]*rot[3+ax] + p[2]*rot[6+ax] + t[ax];
        }
        if (o[11] < -0.8f || o[11] > 45.0f || fabsf(o[3]) > o[11]*th+0.9f || fabsf(o[7]) > o[11]*tv+0.9f)
            continue;
        o[12] = o[13] = o[14] = o[15] = 0;
        per[sh]++;
        n++;
    }
    ReleaseSRWLockExclusive(&s_gb_lock);
    return n;
}

/* ---- the flight ---- */
static float gb_rr(float a, float b) { return a + (b - a) * st_rand(); }

static void gb_turn(float R[9], const float k[3], float a)        /* R = rot(k, a) * R */
{
    float c = cosf(a), s = sinf(a), C = 1.0f - c, x = k[0], y = k[1], z = k[2], N[9];
    float A[9] = { c + x * x * C, x * y * C - z * s, x * z * C + y * s, y * x * C + z * s, c + y * y * C, y * z * C - x * s, z * x * C - y * s, z * y * C + x * s, c + z * z * C };
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            N[i * 3 + j] = A[i * 3] * R[j] + A[i * 3 + 1] * R[3 + j] + A[i * 3 + 2] * R[6 + j];
    memcpy(R, N, sizeof N);
}

static float gb_low(const GbChunk *m)                       /* how far under the chunk's middle its lowest point is (<= 0) */
{
    float low = 0.0f;
    int i;
    for (i = 0; i < s_gb_nhull[m->shape]; i++) {
        const float *v = s_gb_hull[m->shape][i];
        float z = m->R[6] * v[0] + m->R[7] * v[1] + m->R[8] * v[2];
        if (z < low) low = z;
    }
    return low * m->size;
}

static void gb_stain(const float p[3], const float d[3], float mult, int wall, int kind)
{
    int k;
    if (s_gbs_w - s_gbs_r >= GB_STQ || game_stain_get() <= 0) {
        if (kind == ST_CHUNK) s_ck_drop++;
        return;
    }
    if (kind == ST_CHUNK) s_ck_q++;
    k = s_gbs_w++ % GB_STQ;
    memcpy(s_gbs[k].p, p, sizeof s_gbs[k].p);
    if (d) memcpy(s_gbs[k].d, d, sizeof s_gbs[k].d);
    s_gbs[k].mult = mult; s_gbs[k].wall = wall; s_gbs[k].kind = kind;
}

static float gb_stain_mult(float r)
{
    return (game_stain_get() >= 3 ? 1.4f : 1.0f) * s_st_scale * (0.6f + 6.0f * r);
}

/* blood off a meat chunk (cloth and the helmet leave none). The marks share one pool with the game's pools and jet marks, so a whole
 * body leaves at most GB_BUDGET of them: the big pieces' hits and smears first, the bits and the drops in flight only while much is left */
#define GB_BUDGET 170
static int s_gb_bud[16], s_gb_bud_next;
static int s_gb_npool[16];                                          /* small pools this body's pieces may still start */

static void gb_bleed_k(GbChunk *m, const float p[3], const float d[3], float mult, int wall, int minor, int kind)
{
    if (m->kind == GK_CLOTH || m->kind == GK_HELMET || m->nst >= 14 || s_gb_bud[m->bud] <= ((minor || m->kind == GK_BIT) ? 40 : 0))
        return;
    m->nst++; s_gb_bud[m->bud]--;
    gb_stain(p, d, mult, wall, kind);
}
static void gb_bleed(GbChunk *m, const float p[3], const float d[3], float mult, int wall, int minor)
{
    gb_bleed_k(m, p, d, mult, wall, minor, ST_HIT);
}

/* the stain a chunk leaves where it lands: one of the splat shapes, as big as the chunk (a big chunk a big splat, a small one a small splat) */
static float gb_rr(float a, float b);
static void gb_stain(const float p[3], const float d[3], float mult, int wall, int kind);
static float gb_chunk_tile(const GbChunk *m);
/* the spatter round a chunk that struck: 1 to 3 smaller marks thrown out the way it was going (the body's budget has to have room left) */
static void gb_spatter(const GbChunk *m, float tile, float dirx, float diry)
{
    int n = 1 + (int)(st_rand() * 2.99f), i;
    float dl = sqrtf(dirx * dirx + diry * diry);
    if (m->kind == GK_BIT && st_rand() < 0.5f)
        return;
    for (i = 0; i < n; i++) {
        float a = st_rand() * 6.2831853f, rr = gb_rr(0.25f, 1.3f), q[3];
        if (s_gb_bud[m->bud] <= 20)
            return;
        s_gb_bud[m->bud]--;
        q[0] = m->p[0] + cosf(a) * rr; q[1] = m->p[1] + sinf(a) * rr; q[2] = m->fz + 0.5f;
        if (dl > 0.3f) { q[0] += dirx / dl * rr * 0.8f; q[1] += diry / dl * rr * 0.8f; }       /* more of them the way it flew */
        gb_stain(q, NULL, tile * gb_rr(0.30f, 0.65f), 0, ST_CHUNK);
    }
}

static float gb_chunk_tile(const GbChunk *m)
{
    float t = 7.0f * m->r * s_st_scale * (game_stain_get() >= 3 ? 1.2f : 1.0f);
    return t < 0.08f ? 0.08f : t > 1.1f ? 1.1f : t;
}

static void gb_step(GbChunk *m, float dt)
{
    float k = 1.0f - m->drag * dt, wl, low, vh, ns, q, e, tw[3];
    int i;
    if (k < 0.0f) k = 0.0f;
    m->v[2] -= 9.8f * dt;
    for (i = 0; i < 3; i++) { m->v[i] *= k; m->p[i] += m->v[i] * dt; }
    wl = sqrtf(m->w[0] * m->w[0] + m->w[1] * m->w[1] + m->w[2] * m->w[2]);
    if (wl > 0.05f) {
        float ax[3] = { m->w[0] / wl, m->w[1] / wl, m->w[2] / wl };
        gb_turn(m->R, ax, wl * dt);
    }
    if (m->p[2] < m->fz - 15.0f) { m->rest = 1; return; }          /* fell out of the world */
    low = gb_low(m);
    if (m->p[2] + low > m->fz || m->v[2] > 0.0f) {                  /* in the air (contact only on the way down): it drips */
        m->drip -= dt;
        if (m->drip <= 0.0f) {
            m->drip = 0.12f + 0.22f * st_rand();
            if (m->p[2] - m->fz < 3.0f && (m->kind != GK_BIT || st_rand() < 0.3f))
                gb_bleed(m, m->p, NULL, 0.45f * s_st_scale, 0, 1);
        }
        return;
    }
    m->p[2] = m->fz - low;
    if (m->v[2] < -0.6f) {
        if (m->kind != GK_BIT || st_rand() < 0.5f)
            gb_bleed_k(m, m->p, NULL, gb_chunk_tile(m), 0, 0, ST_CHUNK);
        gb_spatter(m, gb_chunk_tile(m), m->v[0], m->v[1]);
        m->tr[0] = m->p[0]; m->tr[1] = m->p[1];
        m->v[2] = -m->v[2] * 0.22f;
        m->v[0] *= 0.65f; m->v[1] *= 0.65f;
        for (i = 0; i < 3; i++) m->w[i] *= 0.55f;
        return;
    }
    m->v[2] = 0.0f;
    vh = sqrtf(m->v[0] * m->v[0] + m->v[1] * m->v[1]);
    ns = vh - 2.2f * dt;
    ns = ns < 0.0f ? 0.0f : ns * powf(0.15f, dt);
    q = vh > 0.0f ? ns / vh : 0.0f;
    m->v[0] *= q; m->v[1] *= q;
    if (vh > 0.35f && m->kind != GK_BIT && (m->p[0] - m->tr[0]) * (m->p[0] - m->tr[0]) + (m->p[1] - m->tr[1]) * (m->p[1] - m->tr[1]) > 0.0196f) {
        gb_bleed_k(m, m->p, NULL, gb_chunk_tile(m) * 0.7f, 0, 0, ST_CHUNK);     /* the smear of its slide */
        m->tr[0] = m->p[0]; m->tr[1] = m->p[1];
    }
    m->gt += dt;
    tw[0] = -m->v[1] / m->r * 0.5f; tw[1] = m->v[0] / m->r * 0.5f; tw[2] = 0.0f;      /* rolling */
    e = dt * 9.0f > 1.0f ? 1.0f : dt * 9.0f;
    for (i = 0; i < 3; i++) m->w[i] += (tw[i] - m->w[i]) * e;
    if (ns < 0.9f) {                                            /* comes to lie on its flat side */
        float ax[3] = { m->R[2], m->R[5], m->R[8] }, s = ax[2] >= 0.0f ? 1.0f : -1.0f, cr[3], l, a;
        cr[0] = ax[1] * s; cr[1] = -ax[0] * s; cr[2] = 0.0f;
        l = sqrtf(cr[0] * cr[0] + cr[1] * cr[1]);
        if (l > 0.03f) {
            cr[0] /= l; cr[1] /= l;
            a = asinf(l > 1.0f ? 1.0f : l);
            gb_turn(m->R, cr, a > 7.0f * dt ? 7.0f * dt : a);
            m->p[2] = m->fz - gb_low(m);
        }
    }
    if (ns < 0.06f && m->gt > 0.7f) {
        if (m->nst == 0 && m->kind != GK_BIT)                       /* it never struck hard enough to leave a mark: it still lies in its own stain */
            gb_bleed_k(m, m->p, NULL, gb_chunk_tile(m), 0, 0, ST_CHUNK);
        m->rest = 1;
    }
}

/* the chunk's turn at the world: walls (and floors crossed) along the way since the last turn, or the floor under it. 1 = a ray was cast */
static int gb_probe(GbChunk *m)
{
    float a[3], b[3], p[3], n[3], dx, dy, dz, l;
    int nok, k;
    if (m->rest) {                              /* it came to rest: is there still a floor under it (the edge of a pier, a hole)? */
        if (m->checked)
            return 0;
        m->checked = 1;
        if ((m->p[0] - m->fp[0]) * (m->p[0] - m->fp[0]) + (m->p[1] - m->fp[1]) * (m->p[1] - m->fp[1]) < 0.01f)
            return 0;
        a[0] = b[0] = m->p[0]; a[1] = b[1] = m->p[1];
        a[2] = m->p[2] + 0.25f; b[2] = m->p[2] - 0.6f;
        if (!st_ray(a, b, p, n, &nok)) { m->rest = 0; m->checked = 0; m->probed = 0; }
        return 1;
    }
    dx = m->p[0] - m->chk[0]; dy = m->p[1] - m->chk[1]; dz = m->p[2] - m->chk[2];
    l = sqrtf(dx * dx + dy * dy + dz * dz);
    if (dx * dx + dy * dy > 0.0144f || fabsf(dz) > 0.3f) {
        memcpy(a, m->chk, sizeof a);
        for (k = 0; k < 3; k++) b[k] = m->p[k] + (m->p[k] - m->chk[k]) / l * m->r;
        if (st_ray(a, b, p, n, &nok) && !st_hit_is_soldier()) {
            float vn;
            if (!nok) { n[0] = -dx / l; n[1] = -dy / l; n[2] = -dz / l; }
            if (n[2] > 0.6f) {                                  /* a floor */
                m->fz = p[2];
                m->p[0] = p[0]; m->p[1] = p[1]; m->p[2] = p[2] + m->r * 0.7f;
                m->fp[0] = p[0]; m->fp[1] = p[1];
            } else {
                vn = m->v[0] * n[0] + m->v[1] * n[1] + m->v[2] * n[2];
                if (vn < 0.0f) {
                    for (k = 0; k < 3; k++) m->v[k] = (m->v[k] - 1.25f * vn * n[k]) * 0.7f;
                    for (k = 0; k < 3; k++) m->w[k] *= 0.6f;
                }
                for (k = 0; k < 3; k++) m->p[k] = p[k] + n[k] * m->r * 0.9f;
                if (vn < -0.5f) {
                    float hl = sqrtf(n[0] * n[0] + n[1] * n[1]);
                    if (hl > 0.2f) {
                        float d[3] = { -n[0] / hl, -n[1] / hl, 0.0f };
                        float from[3] = { p[0] - d[0] * 0.35f, p[1] - d[1] * 0.35f, p[2] };
                        gb_bleed(m, from, d, gb_stain_mult(m->r), 1, 0);
                    }
                }
            }
        }
        memcpy(m->chk, m->p, sizeof m->chk);
        return 1;
    }
    if (m->v[2] <= 0.0f && (!m->probed || (m->p[0] - m->fp[0]) * (m->p[0] - m->fp[0]) + (m->p[1] - m->fp[1]) * (m->p[1] - m->fp[1]) > 0.0625f)) {
        a[0] = b[0] = m->p[0]; a[1] = b[1] = m->p[1];
        a[2] = m->p[2] + 0.25f; b[2] = m->p[2] - 8.0f;
        if (!st_ray(a, b, p, n, &nok))
            m->fz = m->p[2] - 100.0f;           /* nothing under it (water, a drop): it goes on falling */
        else if (!st_hit_is_soldier() && (!nok || n[2] > 0.5f))
            m->fz = p[2];
        m->probed = 1; m->fp[0] = m->p[0]; m->fp[1] = m->p[1];
        return 1;
    }
    return 0;
}

static void gb_bodies_tick(void)
{
    int i;
    for (i = 0; i < GB_BODIES; i++) {
        uint32_t v = s_gbb[i].obj, vt = 0, tm = 0;
        float p[3];
        if (!s_gbb[i].on)
            continue;
        if (!(dm_rd(v, &vt) && vt == 0x317008u) || !(dcp_dead(v) || (dm_rd(v + 0xD8u, &tm) && tm == 19u)) ||
            !dm_rdf(v + 0x60u, &p[0]) || !dm_rdf(v + 0x64u, &p[1]) || !dm_rdf(v + 0x68u, &p[2]) || !st_pos_ok(p[0], p[1], p[2])) {
            s_gbb[i].on = 0;
            nv2a_gib_drop(i);
            continue;
        }
        nv2a_gib_set(i, p[0], p[1], p[2]);
    }
}

/* Where every soldier who is not blown apart stands, for the renderer (nv2a_pb_exec.c, THE OTHER SOLDIERS): the living ones first, then the
 * dead ones that lie near a hidden body. A cut soldier (s_dcl) is not listed: his own draws are the ones that are changed. */
static void gb_soldiers_publish(void)
{
    int i, k, pass, nb = 0;
    float bp[GB_BODIES][2];
    for (i = 0; i < GB_BODIES; i++)
        if (s_gbb[i].on && dm_rdf(s_gbb[i].obj + 0x60u, &bp[nb][0]) && dm_rdf(s_gbb[i].obj + 0x64u, &bp[nb][1]))
            nb++;
    nv2a_sol_begin();
    for (pass = 0; pass < (nb ? 2 : 1); pass++)
        for (i = 0; i < s_kc_nsol; i++) {
            uint32_t v = s_kc_sol[i], vt = 0, tm = 0, rq = 0, lv = 0;
            float p[3], fade = 0.0f;
            int dead;
            if (!(dm_rd(v, &vt) && vt == 0x317008u))
                continue;
            dead = dcp_dead(v) || (dm_rd(v + 0xD8u, &tm) && tm == 19u);
            if (dead != pass)
                continue;
            if (!dm_rdf(v + 0x60u, &p[0]) || !dm_rdf(v + 0x64u, &p[1]) || !dm_rdf(v + 0x68u, &p[2]) || !st_pos_ok(p[0], p[1], p[2]))
                continue;
            if (dead) {
                for (k = 0; k < nb; k++)
                    if (fabsf(p[0] - bp[k][0]) < 4.0f && fabsf(p[1] - bp[k][1]) < 4.0f)
                        break;
                if (k == nb)
                    continue;
            }
            for (k = 0; k < DCL_MAX && s_dcl[k] != v; k++)
                ;
            if (k < DCL_MAX || (nb && gib_is_gibbed(v)))
                continue;
            if (dm_rd(v + 0x2584u, &rq) && rq > 0x80010000u && rq < 0x84000000u)
                dm_rd(rq + 0xCu, &lv);
            dm_rdf(v + 0x2594u, &fade);
            nv2a_sol_add(v, p[0], p[1], p[2], !dead, (int)lv, fade);
        }
    nv2a_sol_end();
}

/* once a game frame (blast_gore_tick) */
static void gib_tick(void)
{
    static LARGE_INTEGER hz, last;
    LARGE_INTEGER now, a, b;
    float dt, sc;
    int i, rays = 0, done;
    static double ray_ms;
    static unsigned ray_n, frames;
    extern int game_freecam_frozen(void);
    extern int game_deadeye_frozen(void);
    extern float game_killcam_scale(void);
    extern float game_deadeye_scale(void);
    extern float game_qte_scale(void);

    if (!hz.QuadPart) QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)hz.QuadPart : 0.0f;
    last = now;
    if (dt > 0.05f) dt = 0.05f;
    if (!s_gb_built)
        gb_build();                                     /* the shapes are made at the first game frame, not at the first explosion (the renderer compiles its shaders meanwhile) */
    gb_bodies_tick();
    gb_soldiers_publish();
    if (!s_gb_live) { s_gbs_r = s_gbs_w; return; }
    sc = game_killcam_scale() * game_deadeye_scale() * game_qte_scale();    /* kill cam, Dead Eye, melee counter: slow motion */
    if (game_freecam_frozen() || game_deadeye_frozen()) sc = 0.0f;
    dt *= sc;

    AcquireSRWLockExclusive(&s_gb_lock);
    for (i = 0; i < GB_MAX; i++) {
        GbChunk *m = &s_gbc[i];
        if (!m->on)
            continue;
        if (m->p[2] < m->fz0 - 12.0f) { m->on = 0; s_gb_live--; continue; }     /* fell into the sea */
        if (m->fade > 0.0f) {
            m->fade -= dt;
            if (m->fade <= 0.0f) { m->on = 0; s_gb_live--; continue; }
        }
        if (!m->rest && dt > 0.0f) {
            float left = dt;
            while (left > 1e-5f && !m->rest) {
                float h = left > 1.0f / 60.0f ? 1.0f / 60.0f : left;
                gb_step(m, h);
                left -= h;
            }
        }
    }
    ReleaseSRWLockExclusive(&s_gb_lock);

    /* the rays: 12 a frame, taking turns (outside the lock: they are guest code; only this thread writes the chunks) */
    if (dt > 0.0f) {
        QueryPerformanceCounter(&a);
        for (i = 0; i < GB_MAX && rays < 12; i++) {
            GbChunk *m = &s_gbc[s_gb_rr];
            s_gb_rr = (s_gb_rr + 1) % GB_MAX;
            if (m->on)
                rays += gb_probe(m);
        }
        QueryPerformanceCounter(&b);
        ray_ms += (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)hz.QuadPart;
        ray_n += (unsigned)rays;
        if (++frames >= 600u) {
            fprintf(stderr, "[GIBS] %ld chunks in the world; world rays %.1f a frame, %.3f ms a frame\n", s_gb_live, (double)ray_n / frames, ray_ms / frames);
            if (s_ck_q || s_ck_drop)
                fprintf(stderr, "[GIBS] chunk stains: queued %u, dropped %u; floor: no hit %u, too close %u, soldier %u; made %u, refused %u; size %.2f..%.2f m\n",
                        s_ck_q, s_ck_drop, s_ck_nohit, s_ck_close, s_ck_sold, s_ck_ok, s_ck_no, (double)s_ck_min, (double)s_ck_max);
            frames = 0; ray_n = 0; ray_ms = 0.0;
        }
    }

    /* GIB POOL (2026-12-18): a large piece that has come to lie (and whose floor was checked) starts a small pool under it; one a frame */
    for (i = 0; i < GB_MAX; i++) {
        extern int blood_pool_new(const float O[3], float R);
        GbChunk *m = &s_gbc[i];
        float o[3], pr;
        static unsigned nlog;
        int ok;
        if (!m->on || m->pool != 1 || !m->rest || !m->checked)
            continue;
        m->pool = 0;
        if (m->fade > 0.0f || !game_blood_pool_get() || game_stain_get() <= 0 || s_gb_npool[m->bud] <= 0 || m->p[2] < m->fz - 1.0f)
            continue;
        s_gb_npool[m->bud]--;
        o[0] = m->p[0]; o[1] = m->p[1]; o[2] = m->fz;
        pr = 1.35f * m->r;
        pr = pr < 0.12f ? 0.12f : pr > 0.21f ? 0.21f : pr;
        ok = blood_pool_new(o, pr);
        if (nlog++ < 40)
            fprintf(stderr, "[GIBS] small pool under a piece (size %.2f, %.2f m) at %.2f %.2f %.2f, radius %.2f ok %d\n", (double)m->sf, (double)m->r,
                    (double)o[0], (double)o[1], (double)o[2], (double)pr, ok);
        break;
    }

    for (done = 0; done < 8 && s_gbs_r != s_gbs_w; done++) {       /* stains: eight a frame */
        int k = s_gbs_r++ % GB_STQ;
        if (s_gbs[k].wall) {
            s_wall_done = 0;
            st_wall(s_gbs[k].p[0], s_gbs[k].p[1], s_gbs[k].p[2], s_gbs[k].d, s_gbs[k].mult);
            if (!s_wall_done) {                                     /* a rough or narrow spot: a small spatter on it */
                float hp[3] = { s_gbs[k].p[0] + s_gbs[k].d[0] * 0.35f, s_gbs[k].p[1] + s_gbs[k].d[1] * 0.35f, s_gbs[k].p[2] };
                float hn[3] = { -s_gbs[k].d[0], -s_gbs[k].d[1], 0.0f };
                st_spawn(hp, hn, (0.07f + 0.05f * st_rand()) * s_gbs[k].mult, s_st_atlas_on ? &k_st_crop[(int)(st_rand() * 11.999f)] : NULL, st_rand() < 0.5f, 0);
            }
        } else
            st_floor(s_gbs[k].p[0], s_gbs[k].p[1], s_gbs[k].p[2] + 0.5f, s_gbs[k].mult, s_gbs[k].kind);
    }
}

/* take the soldier apart: c = the blast's centre. 0 = not done (the caller cuts him the old way) */
static int gib_body(uint32_t s, const float *c)
{
    static const float part[12][7] = {      /* the standing body: capsule a, b (x side, y front, z up), radius */
        { -0.12f, 0, 0.08f, -0.11f, 0, 0.52f }, { -0.11f, 0, 0.52f, -0.09f, 0, 0.95f }, { 0.12f, 0, 0.08f, 0.11f, 0, 0.52f }, { 0.11f, 0, 0.52f, 0.09f, 0, 0.95f },
        { -0.12f, 0, 0.05f, -0.13f, -0.14f, 0.05f }, { 0.12f, 0, 0.05f, 0.13f, -0.14f, 0.05f }, { 0, 0, 1.0f, 0, 0, 1.4f },
        { -0.24f, 0, 1.38f, -0.33f, 0, 1.1f }, { -0.33f, 0, 1.1f, -0.16f, -0.24f, 1.05f }, { 0.24f, 0, 1.38f, 0.33f, 0, 1.1f }, { 0.33f, 0, 1.1f, 0.14f, -0.3f, 1.14f },
        { 0, 0, 1.58f, 0, 0, 1.62f } };
    float p[3], away[2], l, az0, yaw, cy, sy, floor_z, chest[3];
    int kinds[GB_PER], nk = 0, i, live = 0, slot, bi = -1, k, look0;

    if (!kc_pos(s, p) || !st_pos_ok(p[0], p[1], p[2]))
        return 0;
    if (gib_is_gibbed(s))
        return 1;
    s_gb_bud_next = (s_gb_bud_next + 1) & 15;           /* this body's blood marks */
    s_gb_bud[s_gb_bud_next] = GB_BUDGET;
    s_gb_npool[s_gb_bud_next] = 5;
    gb_build();
    chest[0] = p[0]; chest[1] = p[1]; chest[2] = p[2] + 1.0f;
    away[0] = p[0] - c[0]; away[1] = p[1] - c[1];
    l = sqrtf(away[0] * away[0] + away[1] * away[1]);
    if (l > 0.05f) { away[0] /= l; away[1] /= l; }
    else { float a = st_rand() * 6.2831853f; away[0] = cosf(a); away[1] = sinf(a); }

    floor_z = p[2];
    {   /* the floor under him, past his own body */
        float a[3] = { p[0], p[1], p[2] + 1.0f }, b[3] = { p[0], p[1], p[2] - 3.0f }, q[3], n[3];
        int nok;
        for (k = 0; k < 4; k++) {
            if (!st_ray(a, b, q, n, &nok))
                break;
            if (st_hit_is_soldier() || (nok && n[2] < 0.4f)) { a[2] = q[2] - 0.05f; continue; }
            floor_z = q[2];
            break;
        }
    }

    for (i = 0; i < 28; i++) {
        float q = st_rand();
        kinds[nk++] = i < 4 ? GK_BIG : q < 0.45f ? GK_SMALL : GK_MID;
    }
    for (i = 0; i < 34; i++) kinds[nk++] = GK_BIT;

    AcquireSRWLockExclusive(&s_gb_lock);
    for (i = 0; i < GB_MAX; i++)
        live += s_gbc[i].on && !(s_gbc[i].fade > 0.0f);
    while (live + nk > GB_SOFT) {                               /* the oldest shrink away */
        int old = -1;
        for (i = 0; i < GB_MAX; i++)
            if (s_gbc[i].on && !(s_gbc[i].fade > 0.0f) && (old < 0 || s_gbc[i].seq < s_gbc[old].seq))
                old = i;
        if (old < 0)
            break;
        s_gbc[old].fade = 1.0f;
        live--;
    }
    az0 = st_rand() * 6.2831853f;
    look0 = (int)(st_rand() * 3.999f);
    yaw = st_rand() * 6.2831853f;
    cy = cosf(yaw); sy = sinf(yaw);
    for (k = 0; k < nk; k++) {
        GbChunk *m;
        const float *pt = part[(int)(st_rand() * 11.999f)];
        float t = st_rand(), lx, ly, lz, az, el, sp, spin, ax[3], z, r2, ff, scl;
        int kind = kinds[k];
        slot = -1;
        for (i = 0; i < GB_MAX; i++)
            if (!s_gbc[i].on) { slot = i; break; }
        if (slot < 0) {
            for (i = 0, slot = 0; i < GB_MAX; i++)
                if (s_gbc[i].seq < s_gbc[slot].seq) slot = i;
        } else
            s_gb_live++;
        m = &s_gbc[slot];
        memset(m, 0, sizeof *m);
        m->on = 1;
        m->seq = ++s_gb_seq;
        m->kind = kind;
        i = (look0 + k) & 3;                                    /* the four looks take turns: every body gets all of them */
        m->shape = kind == GK_HELMET ? GB_HELM : kind == GK_BIT ? GB_BITS0 + i * 2 + (int)(st_rand() * 1.999f) : i * 8 + (int)(st_rand() * 7.999f);
        m->sf = kind == GK_HELMET ? 1.0f : gb_rr(0.60f, 1.35f);
        m->r = gb_rr(k_gb_rad[kind][0], k_gb_rad[kind][1]) * m->sf;
        m->pool = (kind == GK_BIG || kind == GK_MID) && m->sf >= 1.20f;      /* his 12-18 request: small pools, only under the large pieces (1.20..1.35) */
        m->size = kind == GK_HELMET ? 1.0f : m->r;
        lx = pt[0] + (pt[3] - pt[0]) * t + gb_rr(-0.08f, 0.08f);
        ly = pt[1] + (pt[4] - pt[1]) * t + gb_rr(-0.08f, 0.08f);
        lz = pt[2] + (pt[5] - pt[2]) * t;
        if (kind == GK_HELMET) { lx = 0.0f; ly = 0.0f; lz = 1.72f; }
        m->p[0] = p[0] + lx * cy - ly * sy;
        m->p[1] = p[1] + lx * sy + ly * cy;
        m->p[2] = p[2] + lz;
        ff = (float)k * 0.618034f; ff -= floorf(ff);
        az = az0 + ff * 6.283f + gb_rr(-0.2f, 0.2f);
        el = st_rand() < 0.1f ? gb_rr(1.15f, 1.45f) : gb_rr(0.08f, 1.05f);
        scl = sqrtf(0.085f / m->r);
        scl = scl < 0.6f ? 0.6f : scl > 1.7f ? 1.7f : scl;
        sp = gb_rr(0.45f, 1.2f);
        if (st_rand() < 0.12f) sp += gb_rr(0.4f, 0.9f);
        sp *= 3.0f * scl * (kind == GK_CLOTH ? 0.7f : 1.0f);
        m->v[0] = cosf(az) * cosf(el) * sp + away[0] * 0.45f * sp * 1.2f;
        m->v[1] = sinf(az) * cosf(el) * sp + away[1] * 0.45f * sp * 1.2f;
        m->v[2] = sinf(el) * sp + 1.5f * gb_rr(0.2f, 1.7f);
        m->drag = kind == GK_CLOTH ? 2.2f : 0.028f / m->r;
        spin = 0.9f / m->r;
        spin = (spin < 4.0f ? 4.0f : spin > 26.0f ? 26.0f : spin) * gb_rr(0.4f, 1.0f);
        z = gb_rr(-1.0f, 1.0f); r2 = sqrtf(1.0f - z * z); t = gb_rr(0.0f, 6.2831853f);
        m->w[0] = r2 * cosf(t) * spin; m->w[1] = r2 * sinf(t) * spin; m->w[2] = z * spin;
        m->R[0] = m->R[4] = m->R[8] = 1.0f;
        z = gb_rr(-1.0f, 1.0f); r2 = sqrtf(1.0f - z * z); t = gb_rr(0.0f, 6.2831853f);
        ax[0] = r2 * cosf(t); ax[1] = r2 * sinf(t); ax[2] = z;
        gb_turn(m->R, ax, gb_rr(0.0f, 6.2831853f));
        m->fz = m->fz0 = floor_z;
        m->tr[0] = chest[0]; m->tr[1] = chest[1]; m->drip = 0.05f + 0.2f * st_rand(); m->checked = 0; m->nst = 0; m->bud = s_gb_bud_next;
        memcpy(m->chk, chest, sizeof m->chk);
    }
    ReleaseSRWLockExclusive(&s_gb_lock);

    /* his body is not drawn any more, and no pool waits for a body that is not there */
    for (i = 0; i < GB_BODIES; i++)
        if (!s_gbb[i].on) { bi = i; break; }
    if (bi < 0) { bi = s_gbb_next; s_gbb_next = (s_gbb_next + 1) % GB_BODIES; nv2a_gib_drop(bi); }
    s_gbb[bi].obj = s;
    s_gbb[bi].on = 1;
    nv2a_sol_forget(s);
    {
        float q[3];
        if (dm_rdf(s + 0x60u, &q[0]) && dm_rdf(s + 0x64u, &q[1]) && dm_rdf(s + 0x68u, &q[2]))
            nv2a_gib_set(bi, q[0], q[1], q[2]);
    }
    for (i = 0; i < 8; i++)
        if (s_pp[i].on && s_pp[i].sol == s) { s_pp[i].on = 0; nv2a_pool_anchor_drop(s); }

    /* blood: sprays all round, splats under him and more on the side away from the blast */
    if (game_blood_style_get() >= 2) {
        extern void blood_puff_jet(const float p[3], const float dir[3], float scale, int n);
        extern void blood_puff_exit(const float p[3], const float dir[3], float scale);
        float ad[3] = { away[0], away[1], 0.3f };
        for (i = 0; i < 9; i++) {
            float a = (float)i * 0.698f + gb_rr(-0.3f, 0.3f), up = gb_rr(-0.1f, 1.1f), d[3] = { cosf(a), sinf(a), up }, q[3] = { p[0], p[1], p[2] + gb_rr(0.5f, 1.5f) };
            float n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            d[0] /= n; d[1] /= n; d[2] /= n;
            blood_puff_jet(q, d, 1.7f, 9);
        }
        blood_puff_exit(chest, ad, 2.2f);
    }
    if (game_stain_get() > 0) {
        float m = (game_stain_get() >= 3 ? 1.3f : 1.0f) * s_st_scale, q[3] = { p[0], p[1], floor_z + 0.5f };
        gb_stain(q, NULL, s_st_scale, 0, ST_BLAST);                 /* F1 "Blast blood stain": the big star */
        gb_stain(q, NULL, 3.2f * m, 0, ST_POOL);                    /* the pool under him: a third bigger than the first version */
        q[0] = p[0] + away[0] * 0.6f + gb_rr(-0.2f, 0.2f); q[1] = p[1] + away[1] * 0.6f + gb_rr(-0.2f, 0.2f);
        gb_stain(q, NULL, 2.0f * m, 0, ST_POOL);
        for (i = 0; i < 18; i++) {                                  /* the blast throws it all round the place: 18 chunk-shaped splats out to 3.2 m */
            float a = st_rand() * 6.2831853f, rr = gb_rr(0.5f, 3.2f);
            q[0] = p[0] + cosf(a) * rr + away[0] * 0.5f; q[1] = p[1] + sinf(a) * rr + away[1] * 0.5f;
            gb_stain(q, NULL, gb_rr(0.25f, 0.8f) * s_st_scale * (game_stain_get() >= 3 ? 1.2f : 1.0f), 0, ST_CHUNK);
        }
        for (i = 0; i < 10; i++) {
            float a = st_rand() * 6.2831853f, rr = gb_rr(0.3f, 1.8f);
            q[0] = p[0] + cosf(a) * rr + away[0] * 0.4f; q[1] = p[1] + sinf(a) * rr + away[1] * 0.4f;
            gb_stain(q, NULL, 1.2f * m, 0, ST_HIT);
        }
    }
    fprintf(stderr, "[GIBS] soldier %08X blown apart at %.2f %.2f %.2f (floor %.2f, blast %.2f %.2f %.2f): %d pieces, %ld in the world, body slot %d\n", (unsigned)s,
            (double)p[0], (double)p[1], (double)p[2], (double)floor_z, (double)c[0], (double)c[1], (double)c[2], nk, s_gb_live, bi);
    return 1;
}
