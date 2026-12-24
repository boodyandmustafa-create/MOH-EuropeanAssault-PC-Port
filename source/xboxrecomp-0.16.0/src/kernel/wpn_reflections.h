/* World directions and metric distances from the same pre-weapon frame. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { WR_W = 128, WR_H = 72, WR_N = 15, WR_PEAKS = 24, WR_TRACKS = 40, WR_FACE = 16 };
static int wr_limit(int level)
{
    return level <= 0 ? 0 : level == 1 ? 3 : level == 2 ? 9 : WR_N;
}

/* psenv stores 1 - view depth / 16 in alpha. Multiply axial depth by the
 * unnormalised ray length so lamps at the sides have the same range. */
static float wr_weight(float distance)
{
    if (!(distance > 0.15f && distance < 10.0f)) return 0;
    float x = fmaxf(0,(distance-3.0f)/7.0f);
    return (1-x)*(1-x)*(1+2*x);
}
typedef struct {
    float r[3][3], eye[3], th, tv;
    double time;
    int world, level;
} WrView;
typedef struct {
    float dir[3], col[3], power, radius, range;
} WrLight;
typedef struct {
    WrLight light;
    float eye[3], observed[3], distance, missing;
    int hits;
} WrTrack;
typedef struct {
    WrTrack tracks[WR_TRACKS];
    int slot[WR_N]; /* one-based index, zero is free */
    WrLight lights[WR_N];
    float eye[3];
    double time;
} WrHistory;

static float wr_dot(const float *a, const float *b)
{
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}
static void wr_unit(float *v)
{
    float inv = 1.0f / sqrtf(fmaxf(1e-12f, wr_dot(v, v)));
    for (int i = 0; i < 3; ++i) v[i] *= inv;
}
static void wr_to_view(const float r[3][3], const float *w, float *v)
{
    for (int i = 0; i < 3; ++i) v[i] = w[0]*r[0][i] + w[1]*r[1][i] + w[2]*r[2][i];
}
static float wr_travel2(const float *a, const float *b)
{
    float d[3] = { a[0]-b[0], a[1]-b[1], a[2]-b[2] };
    return wr_dot(d,d);
}

/* Peak against a local ring. Keep compact warm lights even when mip filtering
 * has diluted their luminance. Reject broad sky, walls and long bright edges. */
static int wr_find(const WrView *cam, const uint8_t *rgba, int pitch, WrLight peaks[WR_PEAKS])
{
    static const int ox[8] = { 9,6,0,-6,-9,-6,0,6 }, oy[8] = { 0,5,7,5,0,-5,-7,-5 };
    float l[WR_H][WR_W];
    int count = 0;
    for (int y = 0; y < WR_H; ++y) {
        const uint8_t *p = rgba + y*pitch;
        for (int x = 0; x < WR_W; ++x, p += 4)
            l[y][x] = (p[0]*0.32f + p[1]*0.56f + p[2]*0.12f) / 255.0f;
    }
    for (int y = 3; y < (cam->world ? WR_H-3 : WR_H*5/9); ++y)
    for (int x = 3; x < WR_W-3; ++x) {
        float peak = l[y][x], ring = 0, contrast;
        if (peak < 0.36f) continue;
        int reject = 0;
        for (int j = -2; j <= 2 && !reject; ++j)
            for (int i = -2; i <= 2; ++i) {
                float q = l[y+j][x+i];
                if (q > peak || (q == peak && j*WR_W+i < 0)) { reject = 1; break; }
            }
        if (reject) continue;
        int hot = 0;
        for (int k = 0; k < 8; ++k) {
            int u = x+ox[k], v = y+oy[k];
            float q = l[v<0 ? 0 : v>=WR_H ? WR_H-1 : v][u<0 ? 0 : u>=WR_W ? WR_W-1 : u];
            ring += q;
            hot += q >= peak*0.81f;
        }
        ring *= 0.125f;
        contrast = peak-ring;
        if (hot >= 4 || contrast < 0.13f || peak < ring*1.35f) continue;
        /* Estimate centre, chroma and subtended radius from the bright core.
         * Neighbour colours survive even when the centre clips to white. */
        float sum = 0, sx = 0, sy = 0, xx = 0, yy = 0, xy = 0, c[3] = {0};
        for (int j = -3; j <= 3; ++j)
            for (int i = -3; i <= 3; ++i) {
                float w = l[y+j][x+i] - (ring + 0.42f*contrast);
                if (w <= 0) continue;
                const uint8_t *p = rgba + (y+j)*pitch + 4*(x+i);
                sum += w; sx += i*w; sy += j*w;
                xx += i*i*w; yy += j*j*w; xy += i*j*w;
                for (int k = 0; k < 3; ++k) c[k] += w*p[k];
            }
        sx /= sum; sy /= sum;
        xx = xx/sum-sx*sx; yy = yy/sum-sy*sy; xy = xy/sum-sx*sy;
        if ((xx+0.16f)*(yy+0.16f)-xy*xy < 0.055f*(xx+yy)*(xx+yy)) continue;
        float v[3] = { ((x+0.5f+sx)*2/WR_W-1)*cam->th, (1-(y+0.5f+sy)*2/WR_H)*cam->tv, 1 };
        WrLight p;
        float depth = (255-rgba[y*pitch+4*x+3])*(16.0f/255.0f);
        p.range = depth*sqrtf(wr_dot(v,v));
        float nearWeight = wr_weight(p.range);
        if (nearWeight < 0.025f) continue;
        float area = sum/(0.58f*contrast);
        p.radius = fminf(0.125f, sqrtf(area*cam->th*cam->tv*1.27324f/(WR_W*WR_H*wr_dot(v,v))));
        p.power = fminf(1.6f, contrast*2.3f) * (0.35f+0.65f*peak) * fminf(1,0.63f+0.12f*area);
        p.power *= nearWeight;
        float mx = fmaxf(c[0], fmaxf(c[1],c[2]));
        for (int k = 0; k < 3; ++k) {
            p.dir[k] = wr_dot(cam->r[k],v);
            p.col[k] = c[k]/mx;
        }
        wr_unit(p.dir);
        int at = -1, weakest = 0;
        for (int i = 0; i < count; ++i) {
            if (wr_dot(p.dir,peaks[i].dir) > 0.994f) { at = i; break; }
            if (peaks[i].power < peaks[weakest].power) weakest = i;
        }
        if (at < 0 && count < WR_PEAKS) at = count++;
        else {
            if (at < 0) at = weakest;
            if (peaks[at].power >= p.power) continue;
        }
        peaks[at] = p;
    }
    return count;
}

/* Only the most relevant local lights occupy pixel shader slots. */
static void wr_select(WrHistory *h, float dt, int limit)
{
    for (int j = limit; j < WR_N; ++j) {
        h->slot[j] = 0;
        h->lights[j].power = 0;
    }
    int wanted[WR_TRACKS] = {0};
    float score[WR_TRACKS];
    for (int i = 0; i < WR_TRACKS; ++i) {
        WrTrack *t = &h->tracks[i];
        score[i] = t->hits >= 2 ? t->light.power : 0;
    }
    for (int j = 0; j < limit; ++j)
        if (h->slot[j]) score[h->slot[j]-1] *= 1.32f;
    for (int j = 0; j < limit; ++j) {
        int best = -1;
        for (int i = 0; i < WR_TRACKS; ++i)
            if (score[i] > 0.035f && !wanted[i] && (best < 0 || score[i] > score[best])) best = i;
        if (best < 0) break;
        wanted[best] = 1;
    }

    /* Never teleport a lit lobe to its replacement. Fade the old direction
     * first, then let a confirmed challenger take the free shader slot. */
    float rise = 1-expf(-dt*11), fall = expf(-dt*19);
    for (int j = 0; j < limit; ++j) {
        int i = h->slot[j]-1;
        if (i < 0) continue;
        WrLight *out = &h->lights[j];
        if (wanted[i]) {
            float power = out->power;
            *out = h->tracks[i].light;
            out->power = power + rise*(out->power-power);
            wanted[i] = 0;
        } else {
            out->power *= fall;
            if (out->power < 0.025f) {
                h->slot[j] = 0;
                out->power = 0;
            }
        }
    }
    for (int j = 0; j < limit; ++j) if (!h->slot[j]) {
        int best = -1;
        for (int i = 0; i < WR_TRACKS; ++i)
            if (wanted[i] && (best < 0 || score[i] > score[best])) best = i;
        if (best < 0) break;
        h->slot[j] = best+1;
        h->lights[j] = h->tracks[best].light;
        h->lights[j].power *= rise;
        wanted[best] = 0;
    }
}

static void wr_track(WrHistory *h, const WrView *cam, const WrLight *peaks, int count)
{
    float dt = (float)(cam->time-h->time);
    float move = sqrtf(wr_travel2(cam->eye,h->eye));
    if (dt > 0.4f || dt < 0 || move > 2) memset(h,0,sizeof *h);
    h->time = cam->time;
    memcpy(h->eye,cam->eye,sizeof h->eye);
    dt = fminf(0.1f,fmaxf(0.004f,dt));
    float aim = 1-expf(-dt*12-move*2), blend = 1-expf(-dt*6);
    /* Predict the bearing at the new eye before associating observations.
     * The previous world point is eye + direction * range. */
    for (int i=0; i<WR_TRACKS; ++i) {
        WrTrack *t = &h->tracks[i];
        WrLight *a = &t->light;
        if (!t->hits || a->range <= 0) continue;
        for (int k=0;k<3;++k)
            a->dir[k] = a->dir[k]*a->range + t->eye[k] - cam->eye[k];
        a->range = sqrtf(wr_dot(a->dir,a->dir));
        wr_unit(a->dir);
        memcpy(t->eye,cam->eye,sizeof t->eye);
    }
    int matched[WR_TRACKS] = {0}, used[WR_PEAKS] = {0}, pinned[WR_TRACKS] = {0};
    for (int j = 0; j < WR_N; ++j)
        if (h->slot[j]) pinned[h->slot[j]-1] = 1;

    /* A narrow association gate stops neighbouring windows swapping identity.
     * Allow a little more parallax when the camera translates. */
    float gate = 0.996f-fminf(0.010f,move*0.045f);
    for (int j = 0; j < count; ++j) {
        const WrLight *b = peaks+j;
        float limit = gate;
        int best = -1;
        for (int i = 0; i < WR_TRACKS; ++i) {
            WrTrack *t = &h->tracks[i];
            if (!t->hits || matched[i]) continue;
            float dot = wr_dot(t->light.dir,b->dir);
            if (dot > limit) { limit = dot; best = i; }
        }
        if (best < 0) continue;
        used[j] = matched[best] = 1;
        WrTrack *t = &h->tracks[best];
        WrLight *a = &t->light;
        for (int k = 0; k < 3; ++k) {
            a->dir[k] += aim*(b->dir[k]-a->dir[k]);
            a->col[k] += blend*(b->col[k]-a->col[k]);
        }
        wr_unit(a->dir);
        a->radius += blend*(b->radius-a->radius);
        a->range += blend*(b->range-a->range);
        a->power += blend*(b->power-a->power);
        memcpy(t->eye,cam->eye,sizeof t->eye);
        memcpy(t->observed,cam->eye,sizeof t->observed);
        t->missing = 0;
        t->distance = 0;
        if (t->hits < 8) ++t->hits;
    }
    for (int i = 0; i < WR_TRACKS; ++i) {
        WrTrack *t = &h->tracks[i];
        if (matched[i] || !t->hits) continue;
        float v[3];
        wr_to_view(cam->r,t->light.dir,v);
        int visible = fabsf(v[0]) < 0.91f*cam->th*v[2] && fabsf(v[1]) < 0.86f*cam->tv*v[2];
        /* A miss inside the image can mean occlusion. Outside the frustum
         * there is no such evidence. Only displacement from the last observed
         * eye reduces confidence there, not time, rotation or idle head bob. */
        if (visible || t->hits < 3) {
            t->missing += dt;
            if (t->missing > 0.105f) t->light.power *= expf(-dt*9);
            if (t->hits < 3 && t->missing > 0.15f) t->light.power = 0;
        }
        if (wr_weight(t->light.range) <= 0) t->light.power = 0;
        float dist = fmaxf(0,sqrtf(wr_travel2(cam->eye,t->observed))-0.45f);
        if (dist > t->distance) {
            t->light.power *= expf(-(dist-t->distance)*0.8f);
            t->distance = dist;
        }
        if (t->light.power < 0.015f && !pinned[i]) t->hits = 0;
    }
    for (int j = 0; j < count; ++j) if (!used[j]) {
        int slot = -1;
        for (int i = 0; i < WR_TRACKS; ++i) {
            if (matched[i] || pinned[i]) continue;
            if (!h->tracks[i].hits) { slot = i; break; }
            if (slot < 0 || h->tracks[i].light.power < h->tracks[slot].light.power) slot = i;
        }
        if (slot < 0) continue;
        WrTrack *t = &h->tracks[slot];
        if (t->hits && t->light.power*1.2f >= peaks[j].power) continue;
        memset(t,0,sizeof *t);
        t->light = peaks[j];
        memcpy(t->eye,cam->eye,sizeof t->eye);
        memcpy(t->observed,cam->eye,sizeof t->observed);
        t->hits = matched[slot] = 1;
    }
    wr_select(h,dt,wr_limit(cam->level));
}

/* Coarse local reflection, independent of the direct lobes. Cube faces
 * use D3D order and orientation. Cache only observed directions, in linear light. */
typedef struct {
    uint8_t face[6][WR_FACE][WR_FACE][4];
    float eye[3], anchor[3];
    double time;
} WrProbe;

static void wr_probe_update(WrProbe *probe, const WrView *cam, const uint8_t *rgba, int pitch)
{
    float dt = (float)(cam->time-probe->time);
    float travel = sqrtf(wr_travel2(cam->eye,probe->eye));
    float displacement = sqrtf(wr_travel2(cam->eye,probe->anchor));
    float keep = 1;
    if (dt < 0 || dt > 0.5f || travel > 2 || displacement > 0.35f) {
        keep = dt < 0 || dt > 0.5f || travel > 2 ? 0 : expf(-displacement*0.42f);
        memcpy(probe->anchor,cam->eye,sizeof probe->anchor);
    }
    probe->time = cam->time;
    memcpy(probe->eye,cam->eye,sizeof probe->eye);
    for (int f = 0; f < 6; ++f)
    for (int y = 0; y < WR_FACE; ++y)
    for (int x = 0; x < WR_FACE; ++x) {
        float u = (x+0.5f)*2/WR_FACE-1, v = (y+0.5f)*2/WR_FACE-1;
        float axis[6][3] = {{1,-v,-u},{-1,-v,u},{u,1,v},{u,-1,-v},{u,-v,1},{-u,-v,-1}};
        float d[3];
        wr_to_view(cam->r,axis[f],d);
        uint8_t *dst = probe->face[f][y][x];
        if (d[2] <= 0 || fabsf(d[0]) >= 0.96f*cam->th*d[2] || fabsf(d[1]) >= 0.96f*cam->tv*d[2]) {
            for (int i = 0; i < 4; ++i) dst[i] = (uint8_t)(dst[i]*keep);
            continue;
        }
        int px = (int)((1+d[0]/(cam->th*d[2]))*(WR_W/2));
        int py = (int)((1-d[1]/(cam->tv*d[2]))*(WR_H/2));
        if (px < 1 || px >= WR_W-1 || py < 1 || py >= WR_H-1) continue;
        float old = dst[3] ? keep*0.74f : 0;
        float depth = (255-rgba[py*pitch+4*px+3])*(16.0f/255.0f);
        float weight = wr_weight(depth*sqrtf(wr_dot(d,d))/d[2]);
        for (int k = 0; k < 3; ++k) {
            const uint8_t *p = rgba+py*pitch+4*px+k;
            float avg = (p[-pitch-4]+p[-pitch+4]+p[pitch-4]+p[pitch+4]+p[0]*2)/6.0f;
            dst[k] = (uint8_t)(old*dst[k]+(1-old)*weight*avg*avg/255.0f+0.5f);
        }
        dst[3] = 255;
    }
}
