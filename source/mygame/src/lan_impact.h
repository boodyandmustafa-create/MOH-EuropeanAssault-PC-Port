#pragma once
#include <stdint.h>

/* Only scalar data travels. The relay supplies the shooter by seat.
 * The authority resolves actor references and applies the native hit. */
typedef struct {
    uint32_t serial, life, weapon;
    float damage;
    uint16_t victim, region;
} LanImpact;

enum { LAN_HIT_QUEUE=256 };
typedef struct { uint32_t serial; } LanShooter;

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

enum { LAN_LAUNCH_BATCH=8 };
/* Contact is authoritative on the shooter's machine. Launch records
 * remain on the wire for earlier protocol 18 hosts, but are not proof
 * of contact and may arrive separately. Consume each serial only once. */
static inline const char *lan_hit_error(LanShooter *s,LanImpact h,unsigned from,
    unsigned seats,unsigned connected,const uint32_t deaths[4])
{
    if (!h.serial || (int32_t)(h.serial-s->serial)<=0) return "duplicate";
    s->serial=h.serial;
    if (from>=seats || h.victim>=seats || h.victim==from) return "seat";
    if (!(connected&(1u<<from)) || !(connected&(1u<<h.victim))) return "disconnected";
    if (h.life!=deaths[h.victim]) return "previous-life";
    if (!(h.damage>0 && h.damage<=100)) return "damage";
    if (h.region>=64 || !h.weapon || h.weapon==UINT32_MAX) return "projectile";
    return 0;
}
