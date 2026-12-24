/* RADIO PROP (2026-12-16): the SC-536 handie-talkie in Holt's left hand during an air strike call (mygame\src\radio_call.c).
 * Included by nv2a_pb_exec.c; the hand itself is the heal hand's template mechanism with mods\recomp\radio\radio_hand.txt.
 * Mesh and picture: mods\recomp\radio\sc536_hd.mesh (UVs + normals) and sc536.png (tools\radio\make_radio.py; the player may
 * repaint the picture, it is read again at the next call). Without them: the first model, sc536.mesh (coloured triangles, the
 * colours in a 256 x 256 palette of 4 x 4 texel blocks). The template's "RADIO" line places the radio in camera metres for the
 * recorded hand, so it is turned into the palm bone's bind space once and then simply follows that bone. */
#define HH_RAD_SLOT 1042u               /* the last GPU texture slot (GPU_TEX_SLOTS is one larger) */
#define RAD_MAXT 8192
#define RAD_MAXBTN 2048                 /* vertices of the button */
#define RAD_MAXV (RAD_MAXT * 3)
#define RAD_MAXI (RAD_MAXT * 6)         /* both windings */

static struct { uint8_t tag, pad; uint16_t pal; float p[9], uv[6], n[9]; } s_rad_t[RAD_MAXT];
static int s_rad_nt, s_rad_state;       /* 0 not tried, 1 ready, -1 no mesh */
static int s_rad_hd;                    /* 1 the detailed mesh with its picture */
static uint32_t s_rad_px[256 * 256];
static uint32_t s_rad_toff[1], s_rad_tw[1] = { 256 }, s_rad_th[1] = { 256 };
static float s_rad_vin[RAD_MAXV * 8][4];
static uint32_t s_rad_gi[RAD_MAXI];
static uint32_t s_rad_nv, s_rad_ni;

extern uint32_t *radio_tex_load(uint32_t *w, uint32_t *h);
static uint32_t *s_rad_pic;                                     /* all the mip levels */
static uint32_t s_rad_poff[12], s_rad_pw[12], s_rad_ph[12], s_rad_pn, s_rad_pver = 1;
static FILETIME s_rad_ptime;

static void hh_rad_path(char *path, size_t n, const char *name)
{
    const char *d = getenv("RECOMP_MODS_DIR");
    snprintf(path, n, "%s\\recomp\\radio\\%s", d && d[0] ? d : "mods", name);
}

/* The picture, decoded again only when the file changed. The old copy is not freed: a draw on another thread may still hold it. */
static int hh_rad_pic(void)
{
    char path[512];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    uint32_t w = 0, h = 0, *px, *all, off[12], mw[12], mh[12], total = 0, n = 0, i, l, x, y, cw, ch;
    hh_rad_path(path, sizeof path, "sc536.png");
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa))
        return s_rad_pic != NULL;
    if (s_rad_pic && !memcmp(&fa.ftLastWriteTime, &s_rad_ptime, sizeof s_rad_ptime))
        return 1;
    px = radio_tex_load(&w, &h);
    if (px && (w < 16 || h < 16 || w > 2048 || h > 2048)) {
        free(px);
        px = NULL;
    }
    if (!px) {
        fprintf(stderr, "[RADIO] %s not readable (a PNG of 16..2048 pixels is wanted)\n", path);
        return s_rad_pic != NULL;
    }
    for (cw = w, ch = h, l = 0; l < 12; l++) {
        off[l] = total; mw[l] = cw; mh[l] = ch;
        total += cw * ch;
        n++;
        if (cw == 1 && ch == 1)
            break;
        cw = cw > 1 ? cw / 2 : 1;
        ch = ch > 1 ? ch / 2 : 1;
    }
    all = (uint32_t *)malloc((size_t)total * 4);
    if (!all) {
        free(px);
        return s_rad_pic != NULL;
    }
    for (i = 0; i < w * h; i++)
        all[i] = px[i] | 0xFF000000u;
    free(px);
    for (l = 1; l < n; l++) {
        const uint32_t *s = all + off[l - 1];
        uint32_t *d = all + off[l], sw = mw[l - 1], sh = mh[l - 1];
        for (y = 0; y < mh[l]; y++)
            for (x = 0; x < mw[l]; x++) {
                uint32_t x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : sw - 1;
                uint32_t y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : sh - 1;
                uint32_t p[4] = { s[y0 * sw + x0], s[y0 * sw + x1], s[y1 * sw + x0], s[y1 * sw + x1] }, c, o = 0xFF000000u;
                for (c = 0; c < 24; c += 8)
                    o |= (((p[0] >> c & 255u) + (p[1] >> c & 255u) + (p[2] >> c & 255u) + (p[3] >> c & 255u) + 2u) / 4u) << c;
                d[y * mw[l] + x] = o;
            }
    }
    memcpy(s_rad_poff, off, sizeof off);
    memcpy(s_rad_pw, mw, sizeof mw);
    memcpy(s_rad_ph, mh, sizeof mh);
    s_rad_pn = n;
    s_rad_pic = all;
    s_rad_ptime = fa.ftLastWriteTime;
    s_rad_pver++;
    fprintf(stderr, "[RADIO] picture sc536.png: %ux%u, %u levels\n", w, h, n);
    return 1;
}

/* The detailed mesh: "F tag" and three times "x y z u v nx ny nz". */
static int hh_rad_load_hd(void)
{
    char path[512], line[1024];
    FILE *f;
    hh_rad_path(path, sizeof path, "sc536_hd.mesh");
    f = fopen(path, "r");
    if (!f)
        return 0;
    while (s_rad_nt < RAD_MAXT && fgets(line, sizeof line, f)) {
        float v[24];
        char *q = line + 1, *end;
        int tag, i, j;
        if (line[0] != 'F')
            continue;
        tag = (int)strtol(q, &end, 10);
        if (end == q)
            continue;
        for (i = 0, q = end; i < 24; i++, q = end) {
            v[i] = strtof(q, &end);
            if (end == q)
                break;
        }
        if (i != 24)
            continue;
        s_rad_t[s_rad_nt].tag = (uint8_t)tag;
        for (j = 0; j < 3; j++) {
            memcpy(&s_rad_t[s_rad_nt].p[j * 3], &v[j * 8], 3 * sizeof(float));
            memcpy(&s_rad_t[s_rad_nt].uv[j * 2], &v[j * 8 + 3], 2 * sizeof(float));
            memcpy(&s_rad_t[s_rad_nt].n[j * 3], &v[j * 8 + 5], 3 * sizeof(float));
        }
        s_rad_nt++;
    }
    if (!feof(f) && s_rad_nt == RAD_MAXT)
        fprintf(stderr, "[RADIO] %s: more than %d triangles, the rest is left out\n", path, RAD_MAXT);
    fclose(f);
    return s_rad_nt > 0;
}

static int hh_rad_load(void)
{
    char path[512], line[512];
    const char *d = getenv("RECOMP_MODS_DIR");
    uint32_t pal[4096];
    int npal = 0, i, x, y;
    FILE *f;
    if (s_rad_state)
        return s_rad_state > 0;
    s_rad_state = -1;
    if (hh_rad_pic() && hh_rad_load_hd()) {
        s_rad_hd = 1;
        s_rad_state = 1;
        fprintf(stderr, "[RADIO] mesh: %d triangles with the picture\n", s_rad_nt);
        return 1;
    }
    s_rad_nt = 0;
    snprintf(path, sizeof path, "%s\\recomp\\radio\\sc536.mesh", d && d[0] ? d : "mods");
    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "[RADIO] %s not found: the hand holds nothing\n", path);
        return 0;
    }
    while (s_rad_nt < RAD_MAXT && fgets(line, sizeof line, f)) {
        int tag, r, g, b;
        float *p = s_rad_t[s_rad_nt].p;
        uint32_t c;
        if (sscanf(line, "T %d %d %d %d %f %f %f %f %f %f %f %f %f", &tag, &r, &g, &b, &p[0], &p[1], &p[2], &p[3], &p[4], &p[5], &p[6], &p[7], &p[8]) != 13)
            continue;
        c = 0xFF000000u | ((uint32_t)(r & 255) << 16) | ((uint32_t)(g & 255) << 8) | (uint32_t)(b & 255);
        for (i = 0; i < npal && pal[i] != c; i++)
            ;
        if (i == npal && npal < 4096)
            pal[npal++] = c;
        s_rad_t[s_rad_nt].tag = (uint8_t)tag;
        s_rad_t[s_rad_nt].pal = (uint16_t)(i < 4096 ? i : 4095);
        s_rad_nt++;
    }
    fclose(f);
    if (!s_rad_nt)
        return 0;
    for (i = 0; i < npal; i++)
        for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++)
                s_rad_px[(size_t)((i / 64) * 4 + y) * 256 + (i % 64) * 4 + x] = pal[i];
    fprintf(stderr, "[RADIO] mesh: %d triangles, %d colours\n", s_rad_nt, npal);
    s_rad_state = 1;
    return 1;
}

/* Called at the start of a radio call (before the radio is on): the files are read here, not inside a draw. */
void nv2a_heal_radio_preload(void)
{
    if (hh_rad_load() && s_rad_hd)
        hh_rad_pic();
}

/* what the built vertices depend on; only the button moves between draws, and it is patched in place */
static struct { float m[12], fr[12]; int antenna, nuse; uint32_t sl[5]; float bone; } s_rad_key;
static uint32_t s_rad_btn[RAD_MAXBTN];  /* the button's vertices */
static float s_rad_btn0[RAD_MAXBTN][3], s_rad_push[3], s_rad_built_press;
static uint32_t s_rad_nbtn;

static void hh_rad_press(uint32_t nuse, uint32_t slot, float press)
{
    uint32_t i;
    int a;
    for (i = 0; i < s_rad_nbtn; i++)
        for (a = 0; a < 3; a++)
            s_rad_vin[(size_t)s_rad_btn[i] * nuse + slot][a] = s_rad_btn0[i][a] + s_rad_push[a] * press;
    s_rad_built_press = press;
}

/* The mesh in the bind space of the bone whose template matrix is M (3x4, camera = M * (bind, 1)). */
static int hh_rad_build(const Nv2aGpuProgram *pg, const float M[12], float bone)
{
    uint32_t nuse = pg->nused, sl[16], k;
    float inv[9], det;
    const float *fr = s_tm_radio;                       /* origin, x axis, y axis, z axis of the radio in camera metres */
    int i, j, a;
    if (!nuse || nuse > 8)
        return 0;
    for (k = 0; k < 16; k++)
        sl[k] = s_vin_slot[k] < nuse ? s_vin_slot[k] : 0;
    det = M[0] * (M[5] * M[10] - M[6] * M[9]) - M[1] * (M[4] * M[10] - M[6] * M[8]) + M[2] * (M[4] * M[9] - M[5] * M[8]);
    if (!(fabsf(det) > 1e-12f))
        return 0;
    inv[0] = (M[5] * M[10] - M[6] * M[9]) / det; inv[1] = (M[2] * M[9] - M[1] * M[10]) / det; inv[2] = (M[1] * M[6] - M[2] * M[5]) / det;
    inv[3] = (M[6] * M[8] - M[4] * M[10]) / det; inv[4] = (M[0] * M[10] - M[2] * M[8]) / det; inv[5] = (M[2] * M[4] - M[0] * M[6]) / det;
    inv[6] = (M[4] * M[9] - M[5] * M[8]) / det;  inv[7] = (M[1] * M[8] - M[0] * M[9]) / det;  inv[8] = (M[0] * M[5] - M[1] * M[4]) / det;
    if (s_rad_nv && !memcmp(s_rad_key.m, M, sizeof s_rad_key.m) && !memcmp(s_rad_key.fr, fr, sizeof s_rad_key.fr) && s_rad_key.antenna == s_hh.rad_antenna &&
        s_rad_key.nuse == (int)nuse && !memcmp(s_rad_key.sl, sl, sizeof s_rad_key.sl) && s_rad_key.bone == bone) {
        if (s_rad_built_press != s_hh.rad_press)
            hh_rad_press(nuse, sl[0], s_hh.rad_press);
        return 1;
    }
    memcpy(s_rad_key.m, M, sizeof s_rad_key.m);
    memcpy(s_rad_key.fr, fr, sizeof s_rad_key.fr);
    memcpy(s_rad_key.sl, sl, sizeof s_rad_key.sl);
    s_rad_key.antenna = s_hh.rad_antenna;
    s_rad_key.nuse = (int)nuse;
    s_rad_key.bone = bone;
    for (a = 0; a < 3; a++)                             /* the button goes 5 mm in along the radio's x, under the thumb */
        s_rad_push[a] = 0.005f * (inv[a * 3 + 0] * fr[3] + inv[a * 3 + 1] * fr[4] + inv[a * 3 + 2] * fr[5]);
    s_rad_nv = s_rad_ni = s_rad_nbtn = 0;
    for (i = 0; i < s_rad_nt; i++) {
        float bp[3][3], n[3], u[3], v[3], nl, pu, pv;
        int tag = s_rad_t[i].tag;
        uint32_t base = s_rad_nv;
        if ((tag == 2 && !s_hh.rad_antenna) || (tag == 3 && s_hh.rad_antenna))
            continue;
        for (j = 0; j < 3; j++) {
            const float *p = s_rad_t[i].p + j * 3;
            float x = p[0], cam[3];
            for (a = 0; a < 3; a++)
                cam[a] = fr[a] + fr[3 + a] * x + fr[6 + a] * p[1] + fr[9 + a] * p[2] - M[a * 4 + 3];
            for (a = 0; a < 3; a++)
                bp[j][a] = inv[a * 3 + 0] * cam[0] + inv[a * 3 + 1] * cam[1] + inv[a * 3 + 2] * cam[2];
        }
        for (a = 0; a < 3; a++) { u[a] = bp[1][a] - bp[0][a]; v[a] = bp[2][a] - bp[0][a]; }
        n[0] = u[1] * v[2] - u[2] * v[1]; n[1] = u[2] * v[0] - u[0] * v[2]; n[2] = u[0] * v[1] - u[1] * v[0];
        nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!(nl > 1e-12f))
            continue;
        if (!s_rad_hd) {   /* the normal points away from the radio's middle */
            float c[3], mid[3], cam[3];
            const float *p = s_rad_t[i].p;
            c[0] = (p[0] + p[3] + p[6]) / 3.0f; c[1] = (p[1] + p[4] + p[7]) / 3.0f; c[2] = (p[2] + p[5] + p[8]) / 3.0f;
            for (a = 0; a < 3; a++)
                cam[a] = fr[3 + a] * c[0] + fr[6 + a] * (c[1] - 0.02f) + fr[9 + a] * c[2];
            for (a = 0; a < 3; a++)
                mid[a] = inv[a * 3 + 0] * cam[0] + inv[a * 3 + 1] * cam[1] + inv[a * 3 + 2] * cam[2];
            if (n[0] * mid[0] + n[1] * mid[1] + n[2] * mid[2] < 0.0f)
                nl = -nl;
        }
        pu = ((float)(s_rad_t[i].pal % 64) * 4.0f + 2.0f) / 256.0f;
        pv = ((float)(s_rad_t[i].pal / 64) * 4.0f + 2.0f) / 256.0f;
        for (j = 0; j < 3; j++) {
            float (*vv)[4] = &s_rad_vin[(size_t)s_rad_nv * nuse];
            uint32_t q;
            for (q = 0; q < nuse; q++)
                vv[q][0] = vv[q][1] = vv[q][2] = 0.0f, vv[q][3] = 1.0f;
            vv[sl[0]][0] = bp[j][0]; vv[sl[0]][1] = bp[j][1]; vv[sl[0]][2] = bp[j][2];
            vv[sl[1]][0] = s_rad_hd ? s_rad_t[i].uv[j * 2] : pu; vv[sl[1]][1] = s_rad_hd ? s_rad_t[i].uv[j * 2 + 1] : pv;
            vv[sl[2]][0] = vv[sl[2]][1] = vv[sl[2]][2] = 0.498f;
            vv[sl[3]][0] = n[0] / nl; vv[sl[3]][1] = n[1] / nl; vv[sl[3]][2] = n[2] / nl;
            vv[sl[4]][0] = bone;
            if (s_rad_hd) {                                    /* the mesh's own normal: camera -> bind is M's transpose */
                const float *mn = s_rad_t[i].n + j * 3;
                float nc[3], nb[3], l;
                for (a = 0; a < 3; a++)
                    nc[a] = fr[3 + a] * mn[0] + fr[6 + a] * mn[1] + fr[9 + a] * mn[2];
                for (a = 0; a < 3; a++)
                    nb[a] = M[a] * nc[0] + M[4 + a] * nc[1] + M[8 + a] * nc[2];
                l = sqrtf(nb[0] * nb[0] + nb[1] * nb[1] + nb[2] * nb[2]);
                if (l > 1e-12f)
                    for (a = 0; a < 3; a++)
                        vv[sl[3]][a] = nb[a] / l;
            }
            if (tag == 1 && s_rad_nbtn < RAD_MAXBTN) {
                s_rad_btn[s_rad_nbtn] = s_rad_nv;
                memcpy(s_rad_btn0[s_rad_nbtn], bp[j], sizeof s_rad_btn0[0]);
                s_rad_nbtn++;
            }
            s_rad_nv++;
        }
        s_rad_gi[s_rad_ni++] = base; s_rad_gi[s_rad_ni++] = base + 1; s_rad_gi[s_rad_ni++] = base + 2;
        s_rad_gi[s_rad_ni++] = base + 2; s_rad_gi[s_rad_ni++] = base + 1; s_rad_gi[s_rad_ni++] = base;
    }
    hh_rad_press(nuse, sl[0], s_hh.rad_press);
    return s_rad_nv > 0;
}

/* Right after the left hand's own batch: the radio with the palm bone's (edited) matrix, depth tested against the hand. */
static void heal_radio_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    int q;
    s_hh.rad_pending = 0;
    if (!s_hh.radio || !s_hh.have_radio || s_hh.palm_row < 0 || !hh_rad_load())
        return;
    for (q = 0; q < s_tm_n && !(s_tm[q].nv == s_vin_n && s_tm[q].row == s_hh.palm_row); q++)
        ;
    if (q >= s_tm_n || !hh_rad_build(pg, s_tm[q].m, (float)(s_hh.palm_row - 96))) {
        if (!s_hh.rad_why) {
            s_hh.rad_why = 1;
            HH_LOG("RADIO not drawn: palm row %d (%u vertices) in the template: %d\n", s_hh.palm_row, s_vin_n, q < s_tm_n);
        }
        return;
    }
    {
        Nv2aGpuState s2 = *st;
        Nv2aGpuProgram g2 = *pg;
        s2.tex[0].valid = 1;
        s2.tex[0].slot = HH_RAD_SLOT;
        s2.tex[0].version = 1;
        s2.tex[0].argb = s_rad_px;
        s2.tex[0].levels = 1;
        s2.tex[0].lv_off = s_rad_toff;
        s2.tex[0].lv_w = s_rad_tw;
        s2.tex[0].lv_h = s_rad_th;
        if (s_rad_hd) {
            s2.tex[0].version = s_rad_pver;
            s2.tex[0].argb = s_rad_pic;
            s2.tex[0].levels = s_rad_pn;
            s2.tex[0].lv_off = s_rad_poff;
            s2.tex[0].lv_w = s_rad_pw;
            s2.tex[0].lv_h = s_rad_ph;
        }
        s2.tex[0].from_surface = 0;
        s2.tex[0].force_alpha = 0;
        s2.rs.blend_enable = 0;
        s2.alpha_test = 0;
        g2.vin = (const float (*)[4])s_rad_vin;
        g2.nused = pg->nused;
        nv2a_gpu_draw_program(&s2, &g2, s_rad_nv, s_rad_gi, s_rad_ni);
        if (!s_hh.rad_drawn) {
            s_hh.rad_drawn = 1;
            HH_LOG("RADIO drawn (first): %u vertices, %u indices\n", s_rad_nv, s_rad_ni);
        }
    }
}
