/* Artist-placed point lights. World space, +Z up, metres, linear colours. */
#pragma once
#include "wpn_reflections.h"
#include <stdio.h>

enum { WR_MAX_POINTS = 512 };
static int wr_mission_id(const char *level)
{
    static const int ids[]={1,2,4,5,8,9,11,15,21,22,24};
    if (!level || strncmp(level,"1_",2)) return -1;
    const char *s=level+2;
    if (*s<'1' || *s>'9') return -1;
    int id=*s++-'0';
    if (*s>='0' && *s<='9') id=id*10+(*s++-'0');
    if (*s) return -1;
    for (unsigned i=0;i<sizeof ids/sizeof ids[0];i++) if(id==ids[i]) return id;
    return -1;
}
/* Directional sky key. The baked missions have no runtime sun entity.
 * Start from the port's world key, lowering the elevation at dawn.
 * Match planes.c's daylight list. No moon or night fallback. */
static float wr_sun_profile(int id,float dir[3],float rgb[3])
{
    float power;
    dir[0]=.30f; dir[1]=.20f; dir[2]=.93f;
    rgb[0]=1; rgb[1]=.92f; rgb[2]=.78f;
    switch(id) {
    case 5:
        dir[0]=.896f; dir[1]=-1.082f; dir[2]=.301f;
        rgb[0]=.71f; rgb[1]=.86f; rgb[2]=1; power=1.45f; break;
    case 8: case 9:
        dir[0]=.244f; dir[1]=1.069f; dir[2]=.366f;
        rgb[1]=.74f; rgb[2]=.095f; power=3.65f; break;
    case 15: case 21: case 24:
        dir[2]=.48f; rgb[0]=.72f; rgb[1]=.87f; rgb[2]=1;
        power=id==15 ? 1.05f : 1.45f; break;
    default: return 0;
    }
    wr_unit(dir);
    return power;
}
static float wr_sun_fade(float old,float target,float dt)
{
    return old+(target-old)*(1-expf(-fmaxf(0,dt)*(target>old?12.f:24.f)));
}
/* Transient visual lights never enter the persistent map/history. */
typedef struct { float pos[3]; int local; double start; } WrFlash;
static float wr_flash_sample(const WrFlash *f, double now, const float eye[3],
                             const float r[3][3], float view[3])
{
    double ms=now-f->start;
    if (!(f->start>0 && ms>=0 && ms<105)) return 0;
    float d2=wr_travel2(eye,f->pos);
    if (!(d2<64 && (f->local || d2>.01f))) return 0;
    float rel[3];
    for(int i=0;i<3;i++) rel[i]=f->pos[i]-eye[i];
    wr_to_view(r,rel,view);
    if(f->local) {
        /* The visible flame extends above and beyond the origin. */
        view[1]+=.16f;
        view[2]+=.16f;
    }
    float fade=fminf(1,(float)(105-ms)/85);
    float reach=1-d2/64;
    return fade*fade*(f->local ? 6.5f : 6.f*reach*reach/(1+.15f*d2));
}
typedef struct {
    float pos[3], rgb[3], gain, reach, size;
    int fire;
} WrPoint;

typedef struct {
    int count;
    WrPoint points[WR_MAX_POINTS];
} WrScene;

/* Optional cone attached to each point by its exported origin.
 * Reuse its colour, power and quality slot. A stale attachment stays off. */
typedef struct {
    float axis[3], outer, inner, reach, gain, offset[3];
    int slot;
} WrSpot;

static WrSpot wr_parse_spot(const WrScene *scene, const char *line)
{
    WrSpot off = {0}, s = {0};
    float origin[3], angle, blend;
    char extra;
    if (sscanf(line,"%f %f %f %f %f %f %f %f %f %f %c",
        &origin[0],&origin[1],&origin[2],&s.axis[0],&s.axis[1],&s.axis[2],
        &angle,&blend,&s.reach,&s.gain,&extra)!=10) return off;
    float len2 = wr_dot(s.axis,s.axis);
    if (!(len2>0.99f && len2<1.01f && angle>=1 && angle<=175 &&
          blend>=0 && blend<=1 && s.reach>0 && s.reach<=50 && s.gain>0 && s.gain<=10)) return off;
    wr_unit(s.axis);
    s.outer = cosf(angle*0.00872664626f);
    s.inner = s.outer + (1-s.outer)*blend;
    float best=0.25f*0.25f;
    for (int i=0; i<scene->count; ++i) {
        float d=wr_travel2(origin,scene->points[i].pos);
        if (d<best) {
            best=d;
            s.slot=i+1;
            for(int k=0;k<3;k++) s.offset[k]=origin[k]-scene->points[i].pos[k];
        }
    }
    return s.slot?s:off;
}

static int wr_load_spots(const WrScene *scene, FILE *file, WrSpot *spots)
{
    char line[384];
    int n=0;
    memset(spots,0,sizeof(WrSpot)*WR_MAX_POINTS);
    if(!file || !fgets(line,sizeof line,file)) return 0;
    line[strcspn(line,"\r\n")]=0;
    if(strcmp(line,"MOH_SPOT 1")) return 0;
    while(fgets(line,sizeof line,file)) {
        WrSpot s=wr_parse_spot(scene,line);
        if(!s.slot || spots[s.slot-1].slot) continue;
        spots[s.slot-1]=s;
        ++n;
    }
    return n;
}

/* Sample at a stable carrying height. Horizontal forward comes from camera
 * right, so pitching the view cannot push the sample out of the beam. */
static float wr_beam(const WrSpot *s, const WrPoint *p, const float eye[3], const float r[3][3])
{
    float v[3]={eye[0]-0.45f*r[1][0]-p->pos[0],eye[1]+0.45f*r[0][0]-p->pos[1],
                eye[2]-0.46f-p->pos[2]};
    for(int k=0;k<3;k++) v[k]-=s->offset[k];
    float d=sqrtf(wr_dot(v,v));
    /* Match point-light range at the eye. Only the angular test uses the
     * lowered sample, so the offset does not consume a short cone's reach. */
    float origin[3];
    for(int k=0;k<3;k++) origin[k]=p->pos[k]+s->offset[k];
    float distance=sqrtf(wr_travel2(origin,eye));
    if (!(d>0.001f && distance<s->reach)) return 0;
    float c=wr_dot(v,s->axis)/d;
    if (c<=s->outer) return 0;
    float edge=fminf(1,(c-s->outer)/fmaxf(1e-6f,s->inner-s->outer));
    float end=fminf(1,(1-distance/s->reach)*8);
    float center=(c-s->outer)/(1-s->outer);
    return s->gain*edge*edge*(3-2*edge)*end*end*(3-2*end)*(0.6f+0.4f*center);
}

/* Reject the entire map on a partial record or unsupported version.
 * A valid header with no points deliberately disables the detector. */
static int wr_load_scene(WrScene *scene, FILE *file)
{
    char line[384], extra;
    scene->count = 0;
    if (!file || !fgets(line,sizeof line,file) ||
        strcmp(line,"MOH_LIGHTS 1\n") && strcmp(line,"MOH_LIGHTS 1\r\n") &&
        strcmp(line,"MOH_LIGHTS 1")) return 0;
    int n = 0;
    while (fgets(line,sizeof line,file)) {
        if (!line[strspn(line," \t\r\n")]) continue;
        if (n == WR_MAX_POINTS || (!strchr(line,'\n') && !feof(file))) return 0;
        WrPoint *p = &scene->points[n++];
        char tag = 0;
        int fields = sscanf(line,"point %f %f %f %f %f %f %f %f %f %c %c",
                &p->pos[0],&p->pos[1],&p->pos[2],&p->rgb[0],&p->rgb[1],&p->rgb[2],
                &p->gain,&p->reach,&p->size,&tag,&extra);
        if (fields != 9 && !(fields == 10 && (tag=='F' || tag=='L'))) return 0;
        /* Legacy exports have no Source field. Match only the extractor preset. */
        p->fire = tag=='F' || (fields==9 && p->rgb[0]>.9999f &&
            fabsf(p->rgb[1]-.26f)<.0001f && fabsf(p->rgb[2]-.045f)<.0001f &&
            (fabsf(p->size-.36f)<.0001f || fabsf(p->reach-8.f)<.0001f));
        for (int i = 0; i < 3; ++i)
            if (!(fabsf(p->pos[i]) <= 100000 && p->rgb[i] >= 0 && p->rgb[i] <= 1)) return 0;
        if (!(p->gain >= 0 && p->gain <= 20 && p->reach >= 0.1f && p->reach <= 50 &&
              p->size >= 0 && p->size <= 10)) return 0;
    }
    if (ferror(file)) return 0;
    scene->count = n;
    return 1;
}

/* Rank the combined incident power before assigning slots. A small retention
 * margin keeps near-equal sources from swapping at the quality cutoff. */
static int wr_visible_lights(WrHistory *h, const WrScene *scene, const float eye[3], int level, double now,
                             const WrSpot *spots, const float r[3][3], const float *visibility)
{
    int limit = wr_limit(level), count = 0, chosen[WR_N] = {0};
    float scores[WR_N];
    int keep = now-h->time < 0.3 && wr_travel2(eye,h->eye) < 4;
    memset(h->lights,0,sizeof h->lights);
    for (int j = 0; j < scene->count && limit; ++j) {
        const WrPoint *p = &scene->points[j];
        float d2 = wr_travel2(p->pos,eye);
        if (!(d2 < p->reach*p->reach && d2 > 1e-8f)) continue;
        float d = sqrtf(d2);
        float t = fmaxf(0,(d/p->reach-0.3f)/0.7f);
        float power = p->gain*(1-t)*(1-t)*(1+2*t);
        if(visibility) power*=visibility[j]; /* filter before ranking, including cone gain */
        /* Each cone shares the emitter's colour, angular size and direction.
         * Its falloff modulates radiance, never a separate screen highlight. */
        if (spots && spots[j].slot==j+1)
            power *= 1.0f + wr_beam(&spots[j],p,eye,r);
        float score = power*fmaxf(p->rgb[0],fmaxf(p->rgb[1],p->rgb[2]));
        if (score <= 0.005f) continue;
        if (keep)
            for (int i = 0; i < limit; ++i)
                if (h->slot[i] == j+1) { score *= 1.08f; break; }
        int at = count;
        while (at && score > scores[at-1]) --at;
        if (at >= limit) continue;
        if (count < limit) ++count;
        for (int i = count-1; i > at; --i) {
            scores[i] = scores[i-1];
            chosen[i] = chosen[i-1];
            h->lights[i] = h->lights[i-1];
        }
        scores[at] = score;
        chosen[at] = j+1;
        WrLight *l = &h->lights[at];
        l->range = d;
        l->power = power;
        l->radius = fminf(0.25f,p->size/d);
        for (int k = 0; k < 3; ++k) {
            l->dir[k] = (p->pos[k]-eye[k])/d;
            l->col[k] = sqrtf(p->rgb[k]); /* wpn_bind squares the detector colours */
        }
        /* Animate only after ranking, so a flicker cannot evict a nearby lamp. */
        if (p->fire) {
            double phase = 2.39996323*(j+1);
            float a = (float)sin(now*8.7+phase);
            float b = (float)sin(now*17.3+phase*1.71);
            float c = (float)sin(now*28.9+phase*3.17);
            float heat = .52f*a+.30f*b+.18f*c;
            l->power *= 1+.34f*heat;
            l->col[1] *= 1+.13f*heat;
            l->col[2] *= 1+.19f*heat;
            float sway = fminf(.065f,fminf(.30f*p->size/d,.08f/d));
            l->dir[0] += sway*b;
            l->dir[1] += sway*c*.55f;
            l->dir[2] += sway*heat;
            float inv = 1/sqrtf(wr_dot(l->dir,l->dir));
            for(int k=0;k<3;k++) l->dir[k]*=inv;
        }
    }
    memcpy(h->slot,chosen,sizeof chosen);
    memcpy(h->eye,eye,sizeof h->eye);
    h->time = now;
    return count;
}

/* Camera and source are in world metres. Allow a small inset into the
 * luminous surface, independent of lamp range or artist-defined radius. */
static int wr_clear_path(float fraction,float distance)
{
    return fraction>=0 && (1.f-fraction)*distance<=fminf(.12f,.08f*distance);
}
static float wr_visibility_step(float old,int clear,float dt)
{
    if(!clear) return 0; /* never carry a flash across a closed wall */
    return 1-(1-old)*expf(-fmaxf(0,dt)*30);
}
