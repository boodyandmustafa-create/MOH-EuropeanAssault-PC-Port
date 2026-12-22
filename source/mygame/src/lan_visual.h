#pragma once
#include <math.h>
#include <stdint.h>

/* Presentation history belongs to a single avatar life. Reset on stalls,
 * spawns and discontinuous corrections. */
typedef struct {
    uint32_t actor,life;
    double stamp;
    float x,y,yaw,vx,vy;
} LanVisual;

static int lan_visual_step(LanVisual *v,uint32_t actor,uint32_t life,double now,
                           float x,float y,float yaw,float *dx,float *dy,float *turn)
{
    double dt=now-v->stamp;
    if (!isfinite(x) || !isfinite(y) || !isfinite(yaw)) {
        v->actor=0;
        return 0;
    }
    float ex=v->x-x,ey=v->y-y;
    float distance=hypotf(ex,ey);
    if (v->actor!=actor || v->life!=life || dt<0 || dt>.15 || distance>.55f) {
        *v=(LanVisual){actor,life,now,x,y,yaw,0,0};
        return 0;
    }
    /* A first-order blend at running speed repeatedly hit its distance
     * limit and passed packet steps straight through. Use the exact
     * critically damped response to each measured root instead. */
    float h=(float)dt, rate=1.f/.021f, decay=expf(-rate*h);
    float rx=ex*rate+v->vx, ry=ey*rate+v->vy;
    float vx=(v->vx-rate*h*rx)*decay, vy=(v->vy-rate*h*ry)*decay;
    *dx=(ex+h*rx)*decay;
    *dy=(ey+h*ry)*decay;
    float lag=hypotf(*dx,*dy);
    if (*dx*ex+*dy*ey<=0 || lag>distance) {
        /* Never coast past a stop or continue in the old direction. */
        *dx=*dy=vx=vy=0;
    } else if (lag>.15f) {
        *dx*=.15f/lag;
        *dy*=.15f/lag;
    }
    float retain=expf(-h/.032f);
    float da=remainderf(v->yaw-yaw,6.283185307f)*retain;
    *turn=fmaxf(-.07f,fminf(.07f,da));
    *v=(LanVisual){actor,life,now,x+*dx,y+*dy,yaw+*turn,vx,vy};
    return 1;
}

/* Vertical displacement is independent of the horizontal gait. Follow
 * jump arcs in render time, never coast past a landing or blend a warp. */
typedef struct { uint32_t actor,life; double stamp; float z,v; } LanHeight;

static float lan_height_step(LanHeight *s,uint32_t actor,uint32_t life,double now,float z)
{
    float dt=(float)(now-s->stamp), error=s->z-z;
    if (!isfinite(z)) { s->actor=0; return 0; }
    if (s->actor!=actor || s->life!=life || dt<0 || dt>.15f || fabsf(error)>.65f) {
        *s=(LanHeight){actor,life,now,z,0};
        return 0;
    }
    float rate=50.f, decay=expf(-rate*dt), r=error*rate+s->v;
    float offset=(error+dt*r)*decay;
    float v=(s->v-rate*dt*r)*decay;
    if (offset*error<=0 || fabsf(offset)>fabsf(error)) offset=v=0;
    offset=fmaxf(-.12f,fminf(.12f,offset));
    *s=(LanHeight){actor,life,now,z+offset,v};
    return offset;
}

/* USA 11EFAC has already moved the controller. Its horizontal displacement
 * per simulation tick drives the run blend. A packet-sized correction is
 * not a change of gait. Average two overlapping four-tick windows so a
 * short/long step pair cannot alternate the run and idle poses. */
typedef struct {
    uint32_t actor,life;
    double stamp;
    float samples[7][2];
    unsigned count,quiet;
} LanStride;

static void lan_stride_step(LanStride *s,uint32_t actor,uint32_t life,double now,
                            volatile float *x,volatile float *y)
{
    float vx=*x,vy=*y;
    float speed2=vx*vx+vy*vy;
    if (!life || !(speed2<.25f*.25f)) {
        *s=(LanStride){0};
        return;
    }
    if (actor!=s->actor || life!=s->life || now-s->stamp>.15 || now<s->stamp)
        *s=(LanStride){.actor=actor,.life=life};
    s->stamp=now;
    s->quiet=speed2<.000001f ? s->quiet+1 : 0;
    if (s->quiet>=3) {
        s->count=0;
        s->quiet=3;
        return;
    }
    if (s->count<7) ++s->count;
    for (unsigned j=s->count-1;j>0;j--) {
        s->samples[j][0]=s->samples[j-1][0];
        s->samples[j][1]=s->samples[j-1][1];
    }
    s->samples[0][0]=vx;
    s->samples[0][1]=vy;
    float a=0,b=0,total=0;
    for (unsigned j=0;j<s->count;j++) {
        float w=(float)(j<4 ? j+1 : 7-j);
        a+=w*s->samples[j][0];
        b+=w*s->samples[j][1];
        total+=w;
    }
    *x=a/total;
    *y=b/total;
}
