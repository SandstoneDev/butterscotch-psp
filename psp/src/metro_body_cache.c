#include "metro_body_cache.h"
#include "runner.h"
#include <limits.h>
#include <math.h>
#include <string.h>

// Main-thread-only. Entries own the mask bytes; no pointer to a freed instance
// or mask is ever dereferenced. Pointer values are only part of the exact key.
typedef struct {
    const Sprite* sprite;
    const uint8_t* mask;
    uint32_t id;
    int32_t object, sprite_index, mask_index;
    float x, y, scale_x, scale_y;
    GMLReal angle, left, right, top, bottom;
    uint32_t width, height, bbox_mode, shape, mask_width, mask_height, mask_count, mask_bytes;
    int32_t margin_left, margin_right, margin_top, margin_bottom, origin_x, origin_y, mask_x, mask_y;
    bool box_valid;
} SideKey;
typedef struct {
    const Runner* runner;
    const DataWin* data;
    bool compatibility;
    SideKey side[2];
} PairKey;
typedef struct {
    PairKey key;
    uint8_t masks[2][METRO_BODY_CACHE_MASK_BYTES];
    uint64_t cells;
    unsigned serial;
    bool valid, result;
} Entry;

static Entry entries[METRO_BODY_CACHE_SLOTS];
static MetroBodyCacheStats stats;
static bool enabled, verification;
static int body_object=-1, dead_object=-1;
static unsigned serial;

static unsigned next_serial(void) {
    if (++serial==0) ++serial;
    return serial;
}

void MetroBodyCache_clear(void) {
    for (unsigned i=0;i<METRO_BODY_CACHE_SLOTS;i++) {
        entries[i].valid=false;
        entries[i].serial=0;
    }
    next_serial();
    stats.resets++;
}

void MetroBodyCache_init(int body, int dead, bool active, bool verify) {
    memset(entries,0,sizeof(entries));
    stats=(MetroBodyCacheStats){0};
    next_serial();
    body_object=body; dead_object=dead; enabled=active; verification=verify;
}

static bool body_kind(const Instance* inst) {
    return (body_object >= 0 && inst->objectIndex==body_object) ||
           (dead_object >= 0 && inst->objectIndex==dead_object);
}

static bool stationary(const Instance* inst) {
    return inst->active && !inst->destroyed && inst->physicsBody==NULL &&
        inst->speed==0 && inst->hspeed==0 && inst->vspeed==0 &&
        inst->x==inst->xprevious && inst->y==inst->yprevious;
}

// The destination key was memset to zero: assign fields individually so all
// padding bytes are deterministic as well. No floating-point approximation.
static bool side_key(SideKey* key, const Instance* inst, const Sprite* sprite, InstanceBBox box) {
    if (!isfinite(inst->x) || !isfinite(inst->y) || !isfinite(inst->imageAngle) ||
        !isfinite(inst->imageXscale) || !isfinite(inst->imageYscale) ||
        !isfinite(box.left) || !isfinite(box.right) || !isfinite(box.top) || !isfinite(box.bottom)) {
        stats.invalid++; return false;
    }
    key->sprite=sprite; key->id=inst->instanceId; key->object=inst->objectIndex;
    key->sprite_index=inst->spriteIndex; key->mask_index=inst->maskIndex;
    key->x=inst->x; key->y=inst->y; key->scale_x=inst->imageXscale; key->scale_y=inst->imageYscale;
    key->angle=inst->imageAngle; key->left=box.left; key->right=box.right;
    key->top=box.top; key->bottom=box.bottom; key->box_valid=box.valid;
    key->width=sprite->width; key->height=sprite->height; key->bbox_mode=sprite->bboxMode;
    key->shape=sprite->sepMasks; key->origin_x=sprite->originX; key->origin_y=sprite->originY;
    key->margin_left=sprite->marginLeft; key->margin_right=sprite->marginRight;
    key->margin_top=sprite->marginTop; key->margin_bottom=sprite->marginBottom;
    key->mask_width=sprite->maskWidth; key->mask_height=sprite->maskHeight;
    key->mask_x=sprite->maskOffsetX; key->mask_y=sprite->maskOffsetY;
    key->mask_count=sprite->maskCount;
    if (sprite->sepMasks==1 && sprite->masks && sprite->maskCount) {
        if (!isfinite(inst->imageIndex) || inst->imageIndex<0 || (double)inst->imageIndex>=4294967296.0) {
            stats.invalid++; return false;
        }
        uint64_t bytes=(((uint64_t)sprite->maskWidth+7)/8)*sprite->maskHeight;
        if (bytes > METRO_BODY_CACHE_MASK_BYTES) { stats.oversized++; return false; }
        key->mask=sprite->masks[(uint32_t)inst->imageIndex % sprite->maskCount];
        if (!key->mask || !bytes) { stats.invalid++; return false; }
        key->mask_bytes=(uint32_t)bytes;
    }
    return true;
}

bool MetroBodyCache_lookup(Runner* runner, Instance* a, Instance* b,
    Sprite* sprite_a, Sprite* sprite_b, InstanceBBox box_a, InstanceBBox box_b,
    MetroBodyCacheTicket* ticket, bool* result) {
    *ticket=(MetroBodyCacheTicket){.slot=UINT_MAX};
    stats.calls++;
    if (!enabled) { stats.disabled++; return false; }
    bool kind_a=body_kind(a), kind_b=body_kind(b);
    if (!kind_a && !kind_b) { stats.other_kind++; return false; }
    if (!(kind_a && stationary(a)) && !(kind_b && stationary(b))) {
        stats.moving++; return false;
    }
    PairKey key;
    memset(&key,0,sizeof(key));
    key.runner=runner; key.data=runner->dataWin; key.compatibility=runner->collisionCompatibilityMode;
    if (!side_key(&key.side[0],a,sprite_a,box_a) || !side_key(&key.side[1],b,sprite_b,box_b)) return false;
    stats.eligible++;
    uint32_t hash=a->instanceId*0x9e3779b1u ^ b->instanceId*0x85ebca6bu;
    unsigned slot=(hash ^ (hash>>16)) & (METRO_BODY_CACHE_SLOTS-1);
    Entry* entry=&entries[slot];
    bool same_key=entry->valid && memcmp(&entry->key,&key,sizeof(key))==0;
    bool same_masks=same_key;
    if (same_masks) for (unsigned i=0;i<2;i++) {
        if (key.side[i].mask_bytes && memcmp(entry->masks[i],key.side[i].mask,key.side[i].mask_bytes)!=0) {
            same_masks=false; break;
        }
    }
    if (same_masks) {
        stats.hits++;
        *result=entry->result;
        if (!verification) {
            stats.reused++; stats.saved_cells+=entry->cells;
            return true;
        }
        *ticket=(MetroBodyCacheTicket){.slot=slot,.serial=entry->serial,.checking=true,.expected=entry->result};
        return false;
    }
    stats.misses++;
    if (entry->valid) {
        if (same_key) stats.mask_changes++;
        else if (entry->key.runner==runner && entry->key.side[0].id==a->instanceId && entry->key.side[1].id==b->instanceId)
            stats.pose_changes++;
        else stats.evictions++;
    }
    entry->valid=false;
    memcpy(&entry->key,&key,sizeof(key));
    for (unsigned i=0;i<2;i++) if (key.side[i].mask_bytes)
        memcpy(entry->masks[i],key.side[i].mask,key.side[i].mask_bytes);
    entry->serial=next_serial();
    *ticket=(MetroBodyCacheTicket){.slot=slot,.serial=entry->serial};
    return false;
}

void MetroBodyCache_record(const MetroBodyCacheTicket* ticket, bool result, uint64_t cells) {
    if (ticket->slot>=METRO_BODY_CACHE_SLOTS) return;
    Entry* entry=&entries[ticket->slot];
    if (entry->serial!=ticket->serial) return;
    if (ticket->checking) {
        stats.verified++;
        if (ticket->expected!=result) { stats.errors_total++; enabled=false; }
    }
    entry->result=result; entry->cells=cells; entry->valid=true; stats.stores++;
}

MetroBodyCacheStats MetroBodyCache_stats(void) { return stats; }

void MetroBodyCache_logConfig(FILE* log) {
    if (log) fprintf(log,"event=body_cache_config mode=%s slots=%u mask_limit_b=%u static_b=%zu body=%d player_dead=%d\n",
        enabled ? (verification ? "verify" : "exact") : "off", METRO_BODY_CACHE_SLOTS,
        METRO_BODY_CACHE_MASK_BYTES,sizeof(entries),body_object,dead_object);
}

void MetroBodyCache_publish(FILE* log,unsigned frame) {
    if (!log) return;
    fprintf(log,"event=body_cache frame=%u enabled=%d verify=%d calls=%u eligible=%u hits=%u reused=%u misses=%u stores=%u verified=%u "
        "disabled=%u other_kind=%u moving=%u oversized=%u invalid=%u pose_changes=%u mask_changes=%u evictions=%u resets=%u saved_cells=%llu errors_total=%llu\n",
        frame,enabled,verification,stats.calls,stats.eligible,stats.hits,stats.reused,stats.misses,stats.stores,stats.verified,
        stats.disabled,stats.other_kind,stats.moving,stats.oversized,stats.invalid,stats.pose_changes,stats.mask_changes,
        stats.evictions,stats.resets,(unsigned long long)stats.saved_cells,(unsigned long long)stats.errors_total);
    uint64_t errors=stats.errors_total;
    stats=(MetroBodyCacheStats){0}; stats.errors_total=errors;
}
