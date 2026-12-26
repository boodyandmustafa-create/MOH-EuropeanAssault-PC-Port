#pragma once
#include "lan_contact.h"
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
    uint32_t stopped;
    int moving, settling;
    uint32_t disagreement, last_ack;
    int spawned;
    int teleported;
} LanMotion;

/* A position measured while the stick was still down cannot tell us
 * where the player stopped. Wait for the matching neutral command. */
static void lan_moving(LanMotion *m,int moving,uint32_t now)
{
    if (m->moving && !moving) {
        m->stopped=now;
        m->settling=1;
        m->pending[0]=m->pending[1]=0;
    }
    m->moving=moving;
}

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
    /* The authority may publish several poses for a single controller
     * sample while waiting for another client. Only the first one is
     * time-aligned. Never turn later poses into repeated camera pulls. */
    if (stream && local && reference) {
        if (m->last_ack==ack) return 0;
        m->last_ack=ack;
    }
    float delta[3],dist=0;
    for (int k=0;k<3;k++) {
        delta[k]=host[k]-(reference ? reference[k] : xyz[k]);
        dist+=delta[k]*delta[k];
    }
    /* Never pull the local camera for a single late turn. Allow one
     * short input interval of horizontal drift while the host steers.
     * Keep sustained disagreement, vertical impulses and walls binding. */
    if (stream && local && !snap && reference && m->moving &&
        fabsf(delta[2])<.35f) {
        if (dist<.01f) m->disagreement=0;
        else if (dist>=.09f && !m->disagreement) m->disagreement=now;
        if (dist<1.f && (!m->disagreement || now-m->disagreement<120)) {
            m->remaining=0;
            m->last=now;
            return 0;
        }
    } else m->disagreement=0;
    int idle=local && m->settling && !m->moving;
    if (local && m->settling && !snap && dist<4.f) {
        /* Keep gravity, knockbacks and large discontinuities authoritative.
         * Ignore in-flight horizontal error for at most one history window. */
        if (now-m->stopped<1800 && (!ack || (int32_t)(ack-m->stopped)<(idle ? 80 : 0))) {
            delta[0]=delta[1]=0;
            dist=delta[2]*delta[2];
        } else if (m->moving) m->settling=0;
        else if (dist<.0064f) { m->remaining=0; return 0; }
    }
    int has_interval=m->last!=0;
    unsigned dt=has_interval ? now-m->last : 17;
    m->last=now;
    /* A late snapshot describes the acknowledged input, not the current
     * pose. Snapping to it also deletes every step taken after that input.
     * Preserve that displacement for ordinary horizontal disagreement.
     * Native respawns, major warps and vertical impulses still snap. */
    int walking_error=stream && local && reference && fabsf(delta[2])<1.f && dist<25.f;
    /* A delayed remote actor can be several metres behind on a burst.
     * Bound ordinary motion and keep large warps and spawns immediate. */
    int remote_motion=stream && !local && dist<25.f && fabsf(delta[2])<2.f;
    if (snap || (dist>=4.f && !walking_error && !remote_motion) || !isfinite(dist)) {
        for (int k=0;k<3;k++) xyz[k]=host[k];
        m->settling=m->count=m->remaining=0;
        m->last_ack=m->disagreement=0;
        m->teleported=1;
        return 2;
    }
    m->remaining=0;
    /* Sub-frame differences in the motion of a running actor are not
     * evidence of a collision. Correct sustained discrepancies only. */
    if (stream && local && m->moving && dist<.01f) return 0;
    if (dist<(local ? .0001f : .000001f)) return 0;
    if (dt>50) dt=50;
    float factor=1.f-expf(-(float)dt/(idle ? 36.f : local ? 155.f : stream ? 58.f : 32.f));
    /* The guest moves remote actors too. Limit the extra velocity when
     * correcting the delayed observer view, particularly around turns. */
    float rate=local ? (idle ? .005f : .003f) : (stream ? .004f : .012f);
    if (walking_error && m->moving && dist<1.f) rate=.0016f;
    float max_step=rate*dt;
    if (factor*factor*dist>max_step*max_step) factor=max_step/sqrtf(dist);
    if (stream) {
        /* Replace unsmoothed error with the latest measurement. Do not
         * accumulate corrections during a burst or pause live movement. */
        /* A burst can deliver an update every render frame. Giving a
         * 16 ms correction a 33 ms lifetime throws away half its budget
         * when the next measurement replaces it. */
        m->remaining=(walking_error || remote_motion) && has_interval && dt ? dt : (dt<33 ? 33 : dt);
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

/* Deadlines use counter ticks scaled by 60. Keep fractional periods
 * across frames, but never replay historic input after a missed frame. */
enum { LAN_HZ=60, LAN_WINDOW=64, LAN_TRACK_SIZE=10 };
static int lan_send_due(int64_t *due,int64_t now,int64_t frequency)
{
    int64_t scaled=now*LAN_HZ;
    if (*due && scaled+frequency/4<*due) return 0;
    if (!*due || scaled-*due>=frequency) *due=scaled;
    *due+=frequency;
    return 1;
}

/* Remote views run a short adaptive interval behind the sender. The cursor is in
 * sender time, advanced by local elapsed milliseconds. The two machines
 * do not need synchronized clocks. Never interpolate through a respawn,
 * a level transition or a discontinuous jump. */
typedef struct {
    struct { uint32_t time; float pose[5]; } sample[LAN_TRACK_SIZE];
    uint32_t cursor, rendered, deaths, arrival;
    float jitter;
    float displayed[2];
    int presenting;
    unsigned count;
} LanTrack;

static void lan_track_push(LanTrack *t,uint32_t arrival,uint32_t time,uint32_t deaths,const float pose[5])
{
    for (unsigned k=0;k<5;k++)
        if (!isfinite(pose[k]) || fabsf(pose[k])>(k<3 ? 1e6f : 100.f)) {
            t->count=0;
            return;
        }
    if (t->count) {
        unsigned last=t->count-1;
        uint32_t span=time-t->sample[last].time;
        if (deaths!=t->deaths || span>250 ||
            lan_distance2(t->sample[last].pose,pose)>4.f) t->count=0;
        else if (!span) --t->count;
        else {
            /* Measure interarrival variation independently of clock offset.
             * Grow the buffer quickly on bursts and let it drain gradually. */
            float error=fabsf((float)(arrival-t->arrival)-(float)span);
            if (error>40.f) error=40.f;
            t->jitter+=(error-t->jitter)*(error>t->jitter ? .2f : .04f);
        }
    }
    if (!t->count) {
        t->presenting=0;
        t->jitter=0;
        t->cursor=time;
        t->deaths=deaths;
    }
    t->arrival=arrival;
    if (t->count==LAN_TRACK_SIZE) {
        memmove(t->sample,t->sample+1,(LAN_TRACK_SIZE-1)*sizeof t->sample[0]);
        --t->count;
    }
    t->sample[t->count].time=time;
    memcpy(t->sample[t->count++].pose,pose,5*sizeof(float));
}

static int lan_track_sample(LanTrack *t,uint32_t now,unsigned since_packet,float out[5])
{
    if (!t->count || since_packet>80) return 0;
    unsigned last=t->count-1;
    uint32_t end=t->sample[last].time;
    unsigned elapsed=now-t->rendered;
    t->rendered=now;
    /* Bound backlog even if several snapshots arrived together. A late
     * packet must never rewind playback or extrapolate past the newest pose. */
    unsigned lag=end-t->cursor;
    if (lag>80) lag=80;
    unsigned delay=17+(unsigned)fminf(33.f,2.f*t->jitter);
    unsigned target=since_packet<delay ? delay-since_packet : 0;
    if (t->count==2 && t->cursor==t->sample[0].time) {
        /* Prime the first interval before advancing the playback clock. */
        if (lag>target) lag=target;
    } else {
        /* Steer toward the buffered time instead of pausing on each
         * late packet. Never play backwards or run beyond the last pose. */
        int step=elapsed>80 ? 80 : (int)elapsed;
        int error=(int)lag-step-(int)target;
        int limit=step/8;
        step+=error>limit ? limit : error < -limit ? -limit : error;
        lag=lag>(unsigned)step ? lag-step : 0;
    }
    t->cursor=end-lag;
    unsigned i=0;
    while (i<last && end-t->sample[i+1].time>=lag) ++i;
    const float *a=t->sample[i].pose;
    if (i==last || end-t->sample[i].time<=lag) {
        memcpy(out,a,5*sizeof(float));
        return 1;
    }
    const float *b=t->sample[i+1].pose;
    float f=(float)(t->cursor-t->sample[i].time)/(t->sample[i+1].time-t->sample[i].time);
    for (unsigned k=0;k<4;k++) out[k]=a[k]+(b[k]-a[k])*f;
    out[4]=a[4]+remainderf(b[4]-a[4],6.283185307f)*f;
    return 1;
}

/* A burst may advance the rolling window by several metres.
 * Limit catch-up on the observer only. Never extrapolate through a
 * stop, or blend across a track reset, spawn or large teleport. */
static int lan_track_render(LanTrack *t,uint32_t now,unsigned since_packet,float out[5])
{
    unsigned dt=now-t->rendered;
    if (!lan_track_sample(t,now,since_packet,out)) return 0;
    if (t->presenting && dt<=250) {
        float dx=out[0]-t->displayed[0],dy=out[1]-t->displayed[1];
        float distance=hypotf(dx,dy);
        float limit=.010f*(dt>25 ? 25 : dt);
        if (distance>limit && distance<2.f) {
            out[0]=t->displayed[0]+dx*(limit/distance);
            out[1]=t->displayed[1]+dy*(limit/distance);
        }
    }
    t->presenting=1;
    memcpy(t->displayed,out,sizeof t->displayed);
    return 1;
}

/* Remote upper body only. Two cascaded low-pass stages soften the
 * velocity discontinuity of a packet step. Advance both analytically in
 * elapsed time, independent of render FPS and the number of packets read.
 * Keep our own history so native recoil never feeds back into the filter. */
typedef struct {
    float lead[2], shown[2], jitter;
    uint32_t last, life;
    int active;
} LanLook;

static int lan_look(LanLook *v,uint32_t now,uint32_t life,float pitch,float yaw,
                    volatile float *out_pitch,volatile float *out_yaw)
{
    if (!(fabsf(pitch)<1.57f && fabsf(yaw)<=100.f)) {
        v->active=0;
        return 0;
    }
    const float turn=6.283185307f;
    uint32_t dt=now-v->last;
    float input[2]={pitch,yaw};
    if (!v->active || life!=v->life || dt>200) {
        memcpy(v->lead,input,sizeof input);
        memcpy(v->shown,input,sizeof input);
    } else {
        /* Preserve the normal turn response on stable links. Add at
         * most 8 ms per stage when delivery becomes uneven. */
        float time=dt/(23.f+fminf(8.f,v->jitter*.5f)), decay=expf(-time);
        float error[2];
        for (int k=0;k<2;k++) {
            float a=v->lead[k]-input[k], b=v->shown[k]-input[k];
            if (k) { a=remainderf(a,turn); b=remainderf(b,turn); }
            /* At a stationary target, float rounding can leave the
             * visual angle one representable value short indefinitely. */
            if (fabsf(a)<1.e-6f && fabsf(b)<1.e-6f) a=b=0;
            v->lead[k]=input[k]+a*decay;
            error[k]=(b+time*a)*decay;
        }
        /* Keep the native projectile direction inside the aim check on
         * fast flicks. Never feed smoothed angles to the shot sample. */
        float gap=hypotf(error[0],error[1]);
        float scale=gap>.12f ? .12f/gap : 1.f;
        for (int k=0;k<2;k++) {
            v->shown[k]=input[k]+error[k]*scale;
            if (gap>.12f) v->lead[k]=input[k]+(v->lead[k]-input[k])*scale;
        }
    }
    v->life=life;
    v->active=1;
    v->last=now;
    *out_pitch=v->shown[0];
    *out_yaw=v->shown[1];
    return 1;
}

enum { LAN_TAP=64 };

/* Trigger edges must survive both 60 Hz sampling and multiple network
 * updates consumed in one frame. Keep a short, bounded transition queue. */
typedef struct { float pitch, yaw; uint32_t stamp; LanShotView view; } LanSight;
typedef struct {
    unsigned char value, last, edges[16], count;
    LanSight sight, edge_sights[16], press;
    uint32_t changed;
    unsigned seen, frames;
} LanTrigger;

static void lan_trigger_push(LanTrigger *t, unsigned char v)
{
    /* The native game uses a higher threshold than the network. A
     * light squeeze must cross both thresholds on the same frame. */
    if (v>30 || (v>20 && t->last>30)) v=255;
    if ((v>30)!=(t->last>30)) {
        if (t->count==16) { /* discard the oldest complete pair */
            memmove(t->edges,t->edges+2,14);
            memmove(t->edge_sights,t->edge_sights+2,14*sizeof(LanSight));
            t->count-=2;
        }
        t->edge_sights[t->count]=t->sight;
        t->edges[t->count++]=v;
    } else if (t->count) t->edges[t->count-1]=v;
    else t->value=v;
    t->last=v;
}

/* GetTickCount can advance 31 ms during a single 60 Hz frame. The
 * guest can miss a one-frame press entirely. Keep a press visible for
 * two controller frames as well as the poll interval. The send queue
 * (min_ms=0) serializes edges without adding presentation delay. */
static unsigned char lan_poll_trigger(LanTrigger *t, uint32_t now, unsigned min_ms, int remote)
{
    /* An aimed tap may reach the weapon on the third controller
     * update. Keep it down through that poll unless the muzzle has
     * already consumed the sample. Never extend a held burst. */
    unsigned polls=remote && t->press.stamp ? 3u : 2u;
    int visible=t->value<=30 || t->frames>=polls;
    if (t->count && (!min_ms || !t->frames || (visible && now-t->changed>=min_ms))) {
        t->value=t->edges[0];
        if (t->value>30) {
            t->press=t->edge_sights[0];
            if (t->press.stamp) t->press.stamp=now;
        }
        memmove(t->edges,t->edges+1,--t->count);
        memmove(t->edge_sights,t->edge_sights+1,t->count*sizeof(LanSight));
        t->changed=now;
        t->frames=0;
    }
    if (t->frames<3) ++t->frames;
    return t->value;
}

static unsigned char lan_trigger_read(LanTrigger *t, uint32_t now, unsigned min_ms)
{
    return lan_poll_trigger(t,now,min_ms,0);
}

/* The native muzzle event follows the accepted trigger by several frames.
 * A release or another snapshot can arrive first. Consume only once, so
 * held automatic fire follows current aim. Expire abandoned animations. */
static int lan_take_press(LanTrigger *t, uint32_t now, float *pitch, float *yaw)
{
    if (!t->press.stamp) return 0;
    uint32_t age=now-t->press.stamp;
    t->press.stamp=0;
    if (age>200) return 0;
    *pitch=t->press.pitch;
    *yaw=t->press.yaw;
    return 1;
}

/* Direct play can skip an entire press when a newer sequenced UDP
 * snapshot overtakes the TCP copy. A modulo counter restores the lost
 * transitions, never more than one queue's worth, even across wrap. */
static void lan_trigger_snapshot(LanTrigger *t,unsigned char v,unsigned char serial)
{
    if (t->seen) {
        unsigned missed=(unsigned char)(serial-(t->seen-1));
        if (missed && missed<=8) {
            for (unsigned n=0;n<missed;n++) {
                if (t->last>30) lan_trigger_push(t,0);
                lan_trigger_push(t,255);
            }
        }
    }
    t->seen=1u+serial;
    lan_trigger_push(t,v);
}

/* A reliable round packet can explicitly finish a very short tap.
 * A held trigger remains held until release or input expiry. */
static unsigned char lan_remote_fire(LanTrigger *t, uint32_t now)
{
    return lan_poll_trigger(t,now,20,1);
}

/* 250 ms display samples. Smooth ordinary fluctuation but converge
 * quickly on a route change. Limit pathological samples to the timeout. */
static unsigned lan_display_rtt(unsigned previous,unsigned sample)
{
    if (sample>30000) sample=30000;
    if (!previous || previous>30000) return sample;
    if (sample>previous+100 || previous>sample+100) return (previous+sample+1)/2;
    if (sample>previous) return previous+(sample-previous+3)/4;
    return previous-(previous-sample+3)/4;
}

/* Bound the input pipeline by the recent round trip and the
 * relay's actual throughput. A slow peer must not inflate its own budget
 * by making our queued updates older. One spare packet absorbs jitter. */
typedef struct {
    unsigned rtt, spacing, span, samples, peak;
    int measured;
} LanPacing;

static void lan_observe(LanPacing *p, unsigned rtt, unsigned elapsed, unsigned replies)
{
    /* A lifetime minimum starves the pipeline after a route change.
     * Smooth short spikes and cap queuing feedback from long stalls. */
    if (rtt>1000) rtt=p->measured ? p->rtt : 1000;
    /* Retain a short high-water mark. Shrinking the pipeline on every
     * fast reply can starve the relay on the next slow one. */
    if (rtt>=p->peak) p->peak=rtt;
    else p->peak-=(p->peak-rtt+31)/32;
    if (!p->measured) p->rtt=rtt;
    else p->rtt=(7*p->rtt+rtt+4)/8;
    p->measured=1;
    if (replies && elapsed<1000) {
        /* A delivery gap followed by a burst is not a drop in server
         * tick rate. Count all packets in the interval before shrinking
         * the window, rather than overweighting one slow receive. */
        p->span+=elapsed;
        p->samples+=replies;
        if (p->samples>=8) {
            unsigned spacing=p->span/p->samples;
            if (spacing>150) spacing=150;
            p->spacing=p->spacing ? (p->spacing+spacing+1)/2 : spacing;
            p->span=p->samples=0;
        }
    }
}

static unsigned lan_window(const LanPacing *p)
{
    if (!p->measured) return 4;
    /* Keep a full bandwidth-delay product in flight. Dividing RTT by
     * observed reply spacing creates positive feedback: a burst shrinks
     * the window, causing still wider gaps. Reserve up to two extra
     * slots to recover when delivery is slower than the send clock. */
    unsigned budget=p->peak>p->rtt ? p->peak : p->rtt;
    unsigned reserve=p->spacing>25 ? 2 : p->spacing>18 ? 1 : 0;
    unsigned packets=2+budget*LAN_HZ/1000+reserve;
    if (packets<4) packets=4;
    return packets>LAN_WINDOW ? LAN_WINDOW : packets;
}
