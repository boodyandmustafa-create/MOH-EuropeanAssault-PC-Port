/* THE GEOMETRY MEMORY (GEO, 2026-12-23), included by nv2a_pb_exec.c before raster_batch_program.
 * Walls, trees, props and soldiers are sent by the game every frame as the same index lists into the same vertex arrays (the movement is in the
 * vertex program's constants). Finding the distinct vertices, turning them into floats, building the triangle list and copying both into the
 * card's rings was over 2 ms of the render thread's 8 in a heavy place. Here the finished lists of a batch are kept the second time it is seen
 * and used again while NOTHING that made them has changed: the primitive, the whole index list, the layout and place of every vertex array, the
 * constant inputs, and every byte of guest memory the arrays cover are compared with a saved copy at every draw. So what is drawn is what
 * would have been built, bit for bit; vertices the game rewrites simply fail the comparison and go the ordinary way.
 * nv2a_gpu.c keeps the lists of a batch that comes back in the card's own memory (nv2a_gpu_geo).
 * One reused batch in 1024 is built the ordinary way as well and compared: a difference is logged and turns this off.
 * RECOMP_GEO=0 turns it off. Log: [GEO] */
#define GEO_BUCKETS 8192u
#define GEO_SEEN 16384u
#define GEO_BUDGET ((size_t)128 << 20)
#define GEO_CFG 112
#define GEO_BLKS 16

typedef struct { uint32_t off, len, at; } GeoBlk;
typedef struct GeoEnt {
    Nv2aGpuGeo g;                       /* first: the lists, and where the card holds them */
    struct GeoEnt *next;
    uint64_t key;
    size_t bytes;
    uint32_t last;                      /* GetTickCount of its last draw */
    uint32_t n, prim, used, ncfg, nblk, tris;
    uint32_t cfg[GEO_CFG];
    GeoBlk blk[GEO_BLKS];
    const uint32_t *idx;
    const uint8_t *src;
} GeoEnt;

static GeoEnt *s_geo_tab[GEO_BUCKETS];
static struct { uint64_t key; uint32_t wait; uint32_t bad; } s_geo_seen[GEO_SEEN];
static GeoEnt *s_geo_hit, *s_geo_verify;    /* this batch's */
static uint64_t s_geo_key;                  /* this batch's key; 0 = not one to keep */
static uint32_t s_geo_cfg[GEO_CFG], s_geo_ncfg, s_geo_now;
static size_t s_geo_mem;
static uint32_t s_geo_ents, s_geo_swept;
static int s_geo_on = -1;
static struct { uint64_t batches, hits, vin, vhit, changed, kept, checked, wrong; } s_geo_st;

static int geo_same(const uint8_t *a, const uint8_t *b, size_t n)
{
    while (n >= 64) {
        __m128i x0 = _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)a), _mm_loadu_si128((const __m128i *)b));
        __m128i x1 = _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)(a + 16)), _mm_loadu_si128((const __m128i *)(b + 16)));
        __m128i x2 = _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)(a + 32)), _mm_loadu_si128((const __m128i *)(b + 32)));
        __m128i x3 = _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i *)(a + 48)), _mm_loadu_si128((const __m128i *)(b + 48)));
        if (_mm_movemask_epi8(_mm_and_si128(_mm_and_si128(x0, x1), _mm_and_si128(x2, x3))) != 0xFFFF)
            return 0;
        a += 64; b += 64; n -= 64;
    }
    return !n || !memcmp(a, b, n);
}

static uint64_t geo_mix(uint64_t h, uint32_t v)
{
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

/* the layout of the batch's inputs, and a key from it and a sample of the index list. 0 = not a batch to keep */
static uint64_t geo_describe(uint32_t n, uint32_t used)
{
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t a, k = 0, arrays = 0, i;
    const uint32_t *ix = s_gpu.idx;
    if (s_gpu.inline_active || n < 24u)
        return 0;
    for (a = 0; a < NV2A_VSH_INPUTS; a++) {
        const VertexAttr *at = &s_gpu.attr[a];
        if (!(used & (1u << a)))
            continue;
        s_geo_cfg[k++] = at->type;
        s_geo_cfg[k++] = at->size;
        if (at->size) {
            s_geo_cfg[k++] = at->offset;
            s_geo_cfg[k++] = at->stride;
            arrays++;
        } else {
            memset(&s_geo_cfg[k], 0, 16);
            if (a < NV_VERTEX_ATTRS)
                memcpy(&s_geo_cfg[k], s_gpu.imm_attr[a], 16);
            k += 4;
        }
    }
    if (!arrays)
        return 0;
    s_geo_ncfg = k;
    for (i = 0; i < k; i++)
        h = geo_mix(h, s_geo_cfg[i]);
    h = geo_mix(h, n);
    h = geo_mix(h, s_gpu.prim | (used << 8));
    for (i = 0; i < 8; i++) {
        h = geo_mix(h, ix[i]);
        h = geo_mix(h, ix[n / 2 + i]);
        h = geo_mix(h, ix[n - 1 - i]);
    }
    return h ? h : 1;
}

static void geo_free(GeoEnt **pp)
{
    GeoEnt *e = *pp;
    *pp = e->next;
    s_geo_mem -= e->bytes;
    s_geo_ents--;
    free(e);
}

/* over the budget: what has not been drawn for the longest time goes (another level's, places left behind) */
static void geo_sweep(void)
{
    static const uint32_t age[4] = { 60000, 20000, 5000, 1000 };
    uint32_t k, i;
    s_geo_swept = s_geo_now;
    for (k = 0; k < 4 && s_geo_mem > GEO_BUDGET / 4 * 3; k++)
        for (i = 0; i < GEO_BUCKETS; i++) {
            GeoEnt **pp = &s_geo_tab[i];
            while (*pp) {
                if (s_geo_now - (*pp)->last > age[k])
                    geo_free(pp);
                else
                    pp = &(*pp)->next;
            }
        }
}

/* the kept lists of this batch, NULL = it must be built. Called when the program is decoded (used = its inputs) */
static int geo_src_same(const GeoEnt *e);
static GeoEnt *geo_find(uint32_t n, uint32_t used)
{
    GeoEnt **pp, *e;
    if (s_geo_on < 0) {
        const char *v = getenv("RECOMP_GEO");
        s_geo_on = !(v && v[0] == '0') && !getenv("RECOMP_GPU_VS_CHECK") && !getenv("RECOMP_GPU_VS_TRACE");
    }
    s_geo_key = 0;
    s_geo_verify = NULL;
    if (!s_geo_on)
        return NULL;
    s_geo_key = geo_describe(n, used);
    if (!s_geo_key)
        return NULL;
    s_geo_now = GetTickCount();
    s_geo_st.batches++;
    for (pp = &s_geo_tab[s_geo_key & (GEO_BUCKETS - 1u)]; (e = *pp) != NULL; pp = &e->next)
        if (e->key == s_geo_key && e->n == n && e->prim == s_gpu.prim && e->used == used && e->ncfg == s_geo_ncfg
            && !memcmp(e->cfg, s_geo_cfg, (size_t)s_geo_ncfg * 4))
            break;
    if (!e)
        return NULL;
    if (!geo_same((const uint8_t *)e->idx, (const uint8_t *)s_gpu.idx, (size_t)n * 4))
        goto changed;
    if (!geo_src_same(e))
        goto changed;
    s_geo_st.hits++;
    s_geo_st.vhit += e->g.nv;
    e->last = s_geo_now;
    e->g.uses++;
    if (!(s_geo_st.hits & 1023u)) {
        s_geo_verify = e;               /* built again and compared (geo_store) */
        return NULL;
    }
    return e;
changed:
    {   /* the game rewrites these: not kept again for a while, longer each time */
        uint32_t q = (uint32_t)(s_geo_key >> 17) & (GEO_SEEN - 1u);
        s_geo_st.changed++;
        geo_free(pp);
        if (s_geo_seen[q].key != s_geo_key) {
            s_geo_seen[q].key = s_geo_key;
            s_geo_seen[q].bad = 0;
        }
        s_geo_seen[q].bad++;
        s_geo_seen[q].wait = s_geo_now + (s_geo_seen[q].bad < 3u ? 100u : 5000u);
    }
    return NULL;
}

static int geo_blk_cmp(const void *a, const void *b)
{
    uint32_t x = ((const GeoBlk *)a)->off, y = ((const GeoBlk *)b)->off;
    return x < y ? -1 : x > y;
}

/* do the saved bytes still equal the guest's? */
static int geo_src_same(const GeoEnt *e)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t b;
    for (b = 0; b < e->nblk; b++)
        if (!geo_same(e->src + e->blk[b].at, mem + e->blk[b].off, e->blk[b].len))
            return 0;
    return 1;
}

/* the batch was built the ordinary way (s_fa, s_u_idx, s_vin, s_gi hold it): keep it if it has been seen before */
static void geo_store(uint32_t n)
{
    const uint8_t *mem;
    GeoBlk blk[GEO_BLKS];
    uint32_t q, k, j, nb = 0, lo = 0xFFFFFFFFu, hi = 0, nu = s_vin_n, m;
    size_t src = 0, vin = (size_t)nu * s_vin_nused * 16, need, at;
    uint8_t *p;
    GeoEnt *e;
    if (!s_geo_key)
        return;
    if (s_geo_verify) {
        e = s_geo_verify;
        s_geo_verify = NULL;
        s_geo_st.checked++;
        if (!geo_src_same(e))
            return;                                     /* rewritten between the two readings: nothing to compare */
        if (e->g.nv != nu || e->g.nused != s_vin_nused || e->g.ngi != s_gi_n || memcmp(e->g.vin, s_vin, vin)
            || memcmp(e->g.gi, s_gi, (size_t)s_gi_n * 4)) {
            s_geo_st.wrong++;
            s_geo_on = 0;
            fprintf(stderr, "[GEO] WRONG: a kept batch (%u vertices) is not what the game's data gives: switched off\n", nu);
        }
        return;
    }
    s_geo_st.vin += nu;
    q = (uint32_t)(s_geo_key >> 17) & (GEO_SEEN - 1u);
    if (s_geo_seen[q].key != s_geo_key) {               /* the first time */
        s_geo_seen[q].key = s_geo_key;
        s_geo_seen[q].wait = s_geo_now;
        s_geo_seen[q].bad = 0;
        return;
    }
    if ((int32_t)(s_geo_now - s_geo_seen[q].wait) < 0 || !nu || !s_gi_n)
        return;
    if (s_geo_mem > GEO_BUDGET) {
        if (s_geo_now - s_geo_swept < 2000u)
            return;
        geo_sweep();
    }
    mem = (const uint8_t *)xbox_GetMemoryOffset();
    for (j = 0; j < nu; j++) {
        if (s_u_idx[j] < lo) lo = s_u_idx[j];
        if (s_u_idx[j] > hi) hi = s_u_idx[j];
    }
    for (k = 0; k < s_fa_n; k++) {
        const FastAttr *f = &s_fa[k];
        uint32_t top = hi < f->max_ix ? hi : f->max_ix, el;
        uint64_t end;
        if (!f->kind || lo > top)
            continue;
        el = f->type == 0 || f->type == 6 ? 4u : f->type == 2 ? 4u * f->size : f->type == 4 ? f->size : 2u * f->size;
        blk[nb].off = (uint32_t)(f->base - mem) + lo * f->stride;
        end = (uint64_t)(uint32_t)(f->base - mem) + (uint64_t)top * f->stride + el;
        if (end > 0xFFFFFFFFull || (uint64_t)lo * f->stride > 0xFFFFFFFFull)
            return;
        blk[nb].len = (uint32_t)end - blk[nb].off;
        nb++;
    }
    qsort(blk, nb, sizeof blk[0], geo_blk_cmp);
    for (k = m = 0; k < nb; k++) {                      /* arrays woven into one another are one block */
        if (m && blk[k].off <= blk[m - 1].off + blk[m - 1].len) {
            uint32_t end = blk[k].off + blk[k].len;
            if (end > blk[m - 1].off + blk[m - 1].len)
                blk[m - 1].len = end - blk[m - 1].off;
        } else
            blk[m++] = blk[k];
    }
    nb = m;
    for (k = 0; k < nb; k++) {
        blk[k].at = (uint32_t)src;
        src += ((size_t)blk[k].len + 15u) & ~(size_t)15u;
    }
    if (src > vin * 2 + 4096u)
        return;                                         /* a few vertices strewn over a big array: comparing it all would cost more than it saves */
    need = sizeof *e + 64 + vin + (size_t)s_gi_n * 4 + (size_t)n * 4 + src + 48;
    e = (GeoEnt *)malloc(need);
    if (!e)
        return;
    memset(e, 0, sizeof *e);
    p = (uint8_t *)e;
    at = (sizeof *e + 15u) & ~(size_t)15u;
    at += (16u - ((size_t)(p + at) & 15u)) & 15u;
    memcpy(p + at, s_vin, vin);
    e->g.vin = (const float (*)[4])(p + at);
    at += vin;
    e->src = p + at;
    for (k = 0; k < nb; k++)
        memcpy(p + at + blk[k].at, mem + blk[k].off, blk[k].len);
    at += src;
    memcpy(p + at, s_gi, (size_t)s_gi_n * 4);
    e->g.gi = (const uint32_t *)(p + at);
    at += (size_t)s_gi_n * 4;
    memcpy(p + at, s_gpu.idx, (size_t)n * 4);
    e->idx = (const uint32_t *)(p + at);
    e->g.nv = nu;
    e->g.ngi = s_gi_n;
    e->g.nused = s_vin_nused;
    e->key = s_geo_key;
    e->bytes = need;
    e->last = s_geo_now;
    e->n = n;
    e->prim = s_gpu.prim;
    e->used = s_u_used;
    e->ncfg = s_geo_ncfg;
    memcpy(e->cfg, s_geo_cfg, sizeof e->cfg);
    e->nblk = nb;
    memcpy(e->blk, blk, sizeof blk[0] * nb);
    e->tris = gvs_tris(n);
    /* The game thread may have written into the arrays between the reading above and the copy: read them once more, it must give the same. */
    vin_range(0, nu);
    if (memcmp(e->g.vin, s_vin, vin)) {
        free(e);
        return;
    }
    e->next = s_geo_tab[s_geo_key & (GEO_BUCKETS - 1u)];
    s_geo_tab[s_geo_key & (GEO_BUCKETS - 1u)] = e;
    s_geo_mem += need;
    s_geo_ents++;
    s_geo_st.kept++;
}

static void geo_report(void)
{
    static uint32_t last;
    if (s_geo_on <= 0 || s_geo_now - last < 20000u)
        return;
    if (last && s_geo_st.batches)
        fprintf(stderr, "[GEO] of %llu batches %.1f%% reused (%.1f%% of the vertices), %llu rewritten by the game, %llu kept, now %u in %u MB; compared %llu, wrong %llu\n",
                (unsigned long long)s_geo_st.batches, 100.0 * (double)s_geo_st.hits / (double)s_geo_st.batches,
                100.0 * (double)s_geo_st.vhit / (double)(s_geo_st.vhit + s_geo_st.vin + 1u), (unsigned long long)s_geo_st.changed,
                (unsigned long long)s_geo_st.kept, s_geo_ents, (unsigned)(s_geo_mem >> 20), (unsigned long long)s_geo_st.checked,
                (unsigned long long)s_geo_st.wrong);
    {
        uint64_t c = s_geo_st.checked, w = s_geo_st.wrong;
        memset(&s_geo_st, 0, sizeof s_geo_st);
        s_geo_st.checked = c; s_geo_st.wrong = w;
    }
    last = s_geo_now;
}
