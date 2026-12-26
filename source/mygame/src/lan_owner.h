#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

/* Relay time owns the travel allowance. Batched arrivals share accumulated
 * credit. Neither a forged client clock nor a flood buys extra distance. */
typedef struct {
    uint32_t last,life;
    float feet[3], horizontal, vertical;
    int active, accepted;
} LanOwner;

static inline void lan_anchor(LanOwner *m,const float spawn[3],uint32_t life,uint32_t now)
{
    *m=(LanOwner){.last=now,.life=life,.horizontal=3.f,.vertical=4.f,.active=1};
    memcpy(m->feet,spawn,sizeof m->feet);
}

static inline int lan_owner_move(LanOwner *m,const float feet[3],uint32_t life,uint32_t now)
{
    if (!m->active || m->life!=life) return 0;
    for (int k=0;k<3;k++)
        if (!isfinite(feet[k]) || fabsf(feet[k])>1e6f) return 0;
    float seconds=(now-m->last)*.001f;
    m->last=now;
    m->horizontal=fminf(12.f,m->horizontal+seconds*12.f);
    m->vertical=fminf(32.f,m->vertical+seconds*32.f);
    float xy=hypotf(feet[0]-m->feet[0],feet[1]-m->feet[1]);
    float z=fabsf(feet[2]-m->feet[2]);
    if (!(xy<=m->horizontal && z<=m->vertical)) return 0;
    m->horizontal-=xy;
    m->vertical-=z;
    memcpy(m->feet,feet,sizeof m->feet);
    m->accepted=1;
    return 1;
}
