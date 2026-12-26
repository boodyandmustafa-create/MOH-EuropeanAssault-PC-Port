#pragma once
#include <stdint.h>
#include <stddef.h>
#include <math.h>

/* World step last seen by the shooter and the feet visible at that instant.
 * No victim id, damage amount, or hit multiplier comes from the client. */
typedef struct {
    uint32_t step, live;
    float feet[4][3];
} LanShotView;

typedef struct { LanShotView view; uint32_t time; } LanPast;
enum { LAN_HISTORY=64 };
typedef struct { LanPast frames[LAN_HISTORY]; } LanHistory;

static float lan_distance2(const float a[3],const float b[3])
{
    float x=a[0]-b[0],y=a[1]-b[1],z=a[2]-b[2];
    return x*x+y*y+z*z;
}

/* A smoothed remote pose can trail the acknowledged world by a few
 * snapshots. Project onto the recorded path between adjacent frames.
 * Reject a discontinuous path, including a death or respawn. */
static int lan_witness(const LanHistory *h,const LanShotView *v,
                               unsigned seat,uint32_t now,float result[3])
{
    const float *next=NULL;
    int found=0;
    float error=.16f*.16f;
    for (unsigned j=0;j<10;j++) {
        uint32_t step=v->step-j;
        const LanPast *p=&h->frames[step%LAN_HISTORY];
        if (!step || p->view.step!=step || now-p->time>700 ||
            !(p->view.live&(1u<<seat))) break;
        const float *pos=p->view.feet[seat];
        if (next && !(lan_distance2(next,pos)<1.f)) break;
        float sample[3]={pos[0],pos[1],pos[2]};
        if (next) {
            float len2=lan_distance2(next,pos);
            if (len2>1.e-8f) {
                float dot=0;
                for (unsigned k=0;k<3;k++)
                    dot+=(v->feet[seat][k]-pos[k])*(next[k]-pos[k]);
                float fraction=fminf(1.f,fmaxf(0.f,dot/len2));
                for (unsigned k=0;k<3;k++) sample[k]+=fraction*(next[k]-pos[k]);
            }
        }
        float d=lan_distance2(sample,v->feet[seat]);
        if (d<error) {
            for (unsigned k=0;k<3;k++) result[k]=sample[k];
            error=d;
            found=1;
        }
        next=pos;
    }
    return found;
}

/* Move a ray by the verified change of relative position at its original
 * depth. Preserve the lateral and vertical miss distance, including head
 * height. No target snapping, second projectile or synthetic damage. */
static int lan_contact(const LanHistory *h,const LanShotView *seen,
                       const LanShotView *live,unsigned shooter,uint32_t now,
                       float *pitch,float *yaw)
{
    uint32_t age=live->step-seen->step;
    if (!seen->step || age>=54 || shooter>=4 ||
        !(seen->live&live->live&(1u<<shooter))) return 0;
    const float *src=live->feet[shooter];
    /* Input is predicted locally. Accept small differences only. */
    if (!(lan_distance2(src,seen->feet[shooter])<.6f*.6f)) return 0;
    float dx=-sinf(*yaw),dy=cosf(*yaw),slope=tanf(*pitch);
    float nearest=250.f, x=0,y=0,z=0;
    for (unsigned i=0;i<4;i++) {
        if (i==shooter || !(seen->live&live->live&(1u<<i))) continue;
        float old[3];
        if (!lan_witness(h,seen,i,now,old)) continue;
        const float *dst=live->feet[i];
        const float *last=dst;
        unsigned j=0;
        for (;j<=age;j++) {
            uint32_t step=live->step-j;
            const LanShotView *p=&h->frames[step%LAN_HISTORY].view;
            if (p->step!=step || (p->live&(1u<<i|1u<<shooter))!=(1u<<i|1u<<shooter) ||
                !(lan_distance2(last,p->feet[i])<1.f)) break;
            last=p->feet[i];
        }
        if (j<=age) continue;
        float rx=old[0]-seen->feet[shooter][0],ry=old[1]-seen->feet[shooter][1];
        float rz=old[2]-seen->feet[shooter][2];
        float depth=rx*dx+ry*dy,side=rx*dy-ry*dx,height=1.48f+depth*slope-rz;
        if (!(depth>4.f && depth<nearest && fabsf(side)<.34f &&
              height>0 && height<2.f)) continue;
        float a=dst[0]-src[0]-rx,b=dst[1]-src[1]-ry,c=dst[2]-src[2]-rz;
        float delta=a*a+b*b+c*c;
        if (!(delta>.0004f && delta<4.f && delta<depth*depth*.01f && fabsf(c)<.6f)) continue;
        nearest=depth;
        x=depth*dx+a; y=depth*dy+b; z=depth*slope+c;
    }
    if (nearest==250.f) return 0;
    *pitch=atan2f(z,sqrtf(x*x+y*y));
    *yaw=atan2f(-x,y);
    return 1;
}
