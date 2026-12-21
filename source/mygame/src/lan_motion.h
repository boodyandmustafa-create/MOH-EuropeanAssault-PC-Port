#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

/* Positions at the time each controller sample was sent. A host snapshot
 * echoes the last input it applied. Retain motion since that sample.
 * Move older references by each correction so an acknowledgement repeated
 * over several snapshots cannot apply the same displacement twice. */
typedef struct {
    struct { uint32_t stamp; float xyz[3]; } samples[64];
    unsigned next, count;
    uint32_t last;
} LanMotion;

static void lan_record(LanMotion *m, uint32_t stamp, const volatile float *xyz)
{
    unsigned i=m->next;
    m->samples[i].stamp=stamp;
    for (int k=0;k<3;k++) m->samples[i].xyz[k]=xyz[k];
    m->next=(i+1)%64;
    if (m->count<64) m->count++;
}

/* Return 2 for a discontinuity (spawn/teleport), 1 for a correction. */
static int lan_reconcile(LanMotion *m, volatile float *xyz, const float *host,
                         uint32_t now, uint32_t ack, int local, int snap)
{
    const float *reference=NULL;
    if (local && !snap && ack && now-ack<=1800) {
        for (unsigned n=0;n<m->count;n++) {
            unsigned i=(m->next+63-n)%64;
            if (m->samples[i].stamp==ack) { reference=m->samples[i].xyz; break; }
        }
    }
    float delta[3],dist=0;
    for (int k=0;k<3;k++) {
        delta[k]=host[k]-(reference ? reference[k] : xyz[k]);
        dist+=delta[k]*delta[k];
    }
    unsigned dt=m->last ? now-m->last : 17;
    m->last=now;
    if (snap || dist>=4.f || !isfinite(dist)) {
        for (int k=0;k<3;k++) xyz[k]=host[k];
        m->count=0;
        return 2;
    }
    if (dist<(local ? .0009f : .000025f)) return 0;
    if (dt>50) dt=50;
    float factor=1.f-expf(-(float)dt/(local ? 105.f : 32.f));
    float max_step=(local ? .003f : .012f)*dt;
    if (factor*factor*dist>max_step*max_step) factor=max_step/sqrtf(dist);
    for (int k=0;k<3;k++) {
        float change=delta[k]*factor;
        xyz[k]+=change;
        for (unsigned n=0;n<m->count;n++) m->samples[(m->next+63-n)%64].xyz[k]+=change;
    }
    return 1;
}
