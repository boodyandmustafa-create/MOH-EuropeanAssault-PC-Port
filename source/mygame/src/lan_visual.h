#pragma once
#include <math.h>
#include <stdint.h>

/* Presentation history belongs to a single avatar life. Do not integrate
 * motion or extrapolate across stalls, spawns or discontinuous corrections. */
typedef struct {
    uint32_t actor,life;
    double stamp;
    float x,y,yaw;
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
        *v=(LanVisual){actor,life,now,x,y,yaw};
        return 0;
    }
    /* 32 ms decay. Keep the displayed model within 8 cm and 4 degrees
     * of its current pose, even when the renderer drops frames. */
    float retain=expf(-(float)dt/.032f);
    float pos=distance*retain>.08f ? .08f/distance : retain;
    *dx=ex*pos;
    *dy=ey*pos;
    float da=remainderf(v->yaw-yaw,6.283185307f)*retain;
    *turn=fmaxf(-.07f,fminf(.07f,da));
    *v=(LanVisual){actor,life,now,x+*dx,y+*dy,yaw+*turn};
    return 1;
}
