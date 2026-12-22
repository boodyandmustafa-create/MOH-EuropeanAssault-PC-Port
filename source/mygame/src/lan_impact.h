#pragma once
#include <stdint.h>

/* Only scalar data travels. The relay supplies the shooter by seat.
 * The authority resolves actor references and applies the native hit. */
typedef struct {
    uint32_t serial, life, weapon;
    float damage;
    uint16_t victim, region;
} LanImpact;

enum { LAN_HIT_QUEUE=256, LAN_FLIGHT_STEPS=90 };
typedef struct {
    uint32_t serial, fire, weapon, previous, switched;
} LanShooter;

typedef struct {
    LanImpact hit;
    unsigned shooter;
} LanDelivery;
typedef struct {
    LanDelivery entries[LAN_HIT_QUEUE];
    unsigned first, count;
} LanImpacts;

/* A single read can deliver 32 steps from up to four seats, two
 * impacts each. Never collapse hits into the newest movement sample. */
static inline int lan_enqueue_hit(LanImpacts *q,unsigned shooter,LanImpact hit)
{
    if (q->count>=LAN_HIT_QUEUE) return 0;
    q->entries[(q->first+q->count++)%LAN_HIT_QUEUE]=(LanDelivery){hit,shooter};
    return 1;
}

static inline int lan_pop_hit(LanImpacts *q,LanDelivery *out)
{
    if (!q->count) return 0;
    *out=q->entries[q->first];
    q->first=(q->first+1)%LAN_HIT_QUEUE;
    --q->count;
    return 1;
}

static inline void lan_shooter_sample(LanShooter *s,uint32_t step,int firing,uint32_t weapon)
{
    if (firing) s->fire=step;
    if (weapon && weapon!=s->weapon) {
        s->previous=s->weapon;
        s->switched=step;
        s->weapon=weapon;
    }
}

/* Serial numbers belong to the ordered seat stream. Burn a rejected
 * serial as well, so it cannot become valid on a later life. */
static inline int lan_confirm_hit(LanShooter *s,LanImpact h,unsigned from,
    unsigned seats,unsigned connected,const uint32_t deaths[4],uint32_t step)
{
    if (!h.serial || (int32_t)(h.serial-s->serial)<=0) return 0;
    s->serial=h.serial;
    return h.victim<seats && h.victim!=from && (connected&(1u<<h.victim)) &&
        h.life==deaths[h.victim] && h.damage>0 && h.damage<=100 && h.region<64 &&
        s->fire && step-s->fire<=LAN_FLIGHT_STEPS && h.weapon && h.weapon!=UINT32_MAX &&
        (h.weapon==s->weapon || (h.weapon==s->previous && step-s->switched<=LAN_FLIGHT_STEPS));
}
