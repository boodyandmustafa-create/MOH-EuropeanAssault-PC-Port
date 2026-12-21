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
    float pending[3];
    uint32_t applied;
    unsigned remaining;
    int spawned;
    int teleported;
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
static int lan_correction(LanMotion *m, volatile float *xyz, const float *host,
                         uint32_t now, uint32_t ack, int local, int snap, int stream)
{
    const float *reference=NULL;
    if (local && !snap && ack && now-ack<=1800) {
        for (unsigned n=0;n<m->count;n++) {
            unsigned i=(m->next+63-n)%64;
            if (m->samples[i].stamp==ack) { reference=m->samples[i].xyz; break; }
        }
    }
    /* Never compare the new life to an input from before its spawn.
     * Acknowledgements can repeat while the host is waiting for input. */
    if (stream && local && !snap && ack && !reference) return 0;
    float delta[3],dist=0;
    for (int k=0;k<3;k++) {
        delta[k]=host[k]-(reference ? reference[k] : xyz[k]);
        dist+=delta[k]*delta[k];
    }
    unsigned dt=m->last ? now-m->last : 17;
    m->last=now;
    if (snap || dist>=4.f || !isfinite(dist)) {
        for (int k=0;k<3;k++) xyz[k]=host[k];
        m->count=m->remaining=0;
        m->teleported=1;
        return 2;
    }
    m->remaining=0;
    if (dist<(local ? .0001f : .000001f)) return 0;
    if (dt>50) dt=50;
    float factor=1.f-expf(-(float)dt/(local ? 105.f : 32.f));
    float max_step=(local ? .003f : .012f)*dt;
    if (factor*factor*dist>max_step*max_step) factor=max_step/sqrtf(dist);
    if (stream) {
        /* Replace unsmoothed error with the latest measurement. Do not
         * accumulate corrections during a burst or pause live movement. */
        m->remaining=dt<33 ? 33 : dt;
        m->applied=now;
        for (int k=0;k<3;k++) m->pending[k]=delta[k]*factor;
        return 1;
    }
    for (int k=0;k<3;k++) {
        float change=delta[k]*factor;
        xyz[k]+=change;
        for (unsigned n=0;n<m->count;n++) m->samples[(m->next+63-n)%64].xyz[k]+=change;
    }
    return 1;
}

/* Dead and loading actors may still have the last life's transform.
 * Wait for both native actors to be alive before copying a spawn. */
static int lan_live_pose(LanMotion *m, volatile float *xyz, const float *host,
                         uint32_t now, uint32_t ack, int local, int reset,
                         int stream, int alive)
{
    if (!alive) {
        memset(m,0,sizeof *m);
        return 0;
    }
    /* A collision impulse can invalidate the current position even
     * when the old acknowledged sample agreed with the host. */
    float gap=0;
    for (int k=0;k<3;k++) {
        float d=xyz[k]-host[k];
        gap+=d*d;
    }
    if (!isfinite(gap) || gap>64.f) reset=1;
    if (!m->spawned) reset=1;
    m->spawned=1;
    return lan_correction(m,xyz,host,now,ack,local,reset,stream);
}

static int lan_reconcile(LanMotion *m, volatile float *xyz, const float *host,
                         uint32_t now, uint32_t ack, int local, int snap)
{
    return lan_correction(m,xyz,host,now,ack,local,snap,0);
}

static void lan_smooth(LanMotion *m, volatile float *xyz, uint32_t now)
{
    if (!m->remaining) return;
    unsigned dt=now-m->applied;
    if (dt>250) { m->remaining=0; return; }
    if (dt>m->remaining) dt=m->remaining;
    for (int k=0;k<3;k++) {
        float d=m->pending[k]*dt/m->remaining;
        m->pending[k]-=d;
        xyz[k]+=d;
        for (unsigned n=0;n<m->count;n++) m->samples[(m->next+63-n)%64].xyz[k]+=d;
    }
    m->applied=now;
    m->remaining-=dt;
}

/* Trigger edges must survive both 30 Hz sampling and multiple network
 * updates consumed in one frame. Keep a short, bounded transition queue. */
typedef struct {
    unsigned char value, last, edges[16], count;
    uint32_t changed;
    unsigned held_samples;
} LanTrigger;

static void lan_trigger_push(LanTrigger *t, unsigned char v)
{
    if (v<=30) t->held_samples=0;
    else if (t->held_samples<3) ++t->held_samples;
    if ((v>30)!=(t->last>30)) {
        if (t->count==16) { /* discard the oldest complete pair */
            memmove(t->edges,t->edges+2,14);
            t->count-=2;
        }
        t->edges[t->count++]=v;
    } else if (t->count) t->edges[t->count-1]=v;
    else t->value=v;
    t->last=v;
}

/* Keep each transition visible to USB polling for at least 20 ms.
 * At low frame rates a single frame already covers that interval. */
static unsigned char lan_trigger_read(LanTrigger *t, uint32_t now, unsigned min_ms)
{
    if (t->count && (!t->changed || now-t->changed>=min_ms)) {
        t->value=t->edges[0];
        memmove(t->edges,t->edges+1,--t->count);
        t->changed=now;
    }
    return t->value;
}

/* At 30 Hz one or two samples can represent a tap. Do not turn
 * a delayed release into a full burst. A third pressed sample
 * confirms sustained fire and uses the normal input expiry. */
static unsigned char lan_remote_fire(LanTrigger *t, uint32_t now)
{
    unsigned char v=lan_trigger_read(t,now,20);
    if (v>30 && !t->count && t->held_samples<3 && now-t->changed>=65)
        return 0;
    return v;
}

/* Bound the input pipeline by the recent round trip and the
 * relay's actual throughput. A slow peer must not inflate its own budget
 * by making our queued updates older. One spare packet absorbs jitter. */
typedef struct {
    unsigned rtt, spacing;
    int measured;
} LanPacing;

static void lan_observe(LanPacing *p, unsigned rtt, unsigned elapsed, unsigned replies)
{
    /* A lifetime minimum starves the pipeline after a route change.
     * Smooth short spikes and cap queuing feedback from long stalls. */
    if (rtt>1000) rtt=p->measured ? p->rtt : 1000;
    if (!p->measured) p->rtt=rtt;
    else p->rtt=(7*p->rtt+rtt+4)/8;
    p->measured=1;
    if (replies && elapsed<1000) {
        unsigned spacing=elapsed/replies;
        if (spacing>150) spacing=150;
        p->spacing=p->spacing ? (7*p->spacing+spacing+4)/8 : spacing;
    }
}

static unsigned lan_window(const LanPacing *p)
{
    if (!p->measured) return 4;
    unsigned interval=p->spacing>33 ? p->spacing : 33;
    unsigned packets=2+p->rtt/interval;
    return packets>32 ? 32 : packets;
}
