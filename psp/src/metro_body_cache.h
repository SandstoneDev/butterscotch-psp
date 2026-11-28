#ifndef METRO_BODY_CACHE_H
#define METRO_BODY_CACHE_H

#include "data_win.h"
#include "instance.h"
#include <stdint.h>
#include <stdio.h>

struct Runner;
enum { METRO_BODY_CACHE_SLOTS=64, METRO_BODY_CACHE_MASK_BYTES=1024 };
typedef struct {
    unsigned slot, serial;
    bool checking, expected;
} MetroBodyCacheTicket;
typedef struct {
    unsigned calls, eligible, hits, reused, misses, stores, verified;
    unsigned disabled, other_kind, moving, oversized, invalid;
    unsigned pose_changes, mask_changes, evictions, resets;
    uint64_t saved_cells, errors_total;
} MetroBodyCacheStats;

void MetroBodyCache_init(int body_object, int player_dead_object, bool enabled, bool verify);
void MetroBodyCache_clear(void);
bool MetroBodyCache_lookup(struct Runner* runner, Instance* a, Instance* b,
    Sprite* sprite_a, Sprite* sprite_b, InstanceBBox box_a, InstanceBBox box_b,
    MetroBodyCacheTicket* ticket, bool* result);
void MetroBodyCache_record(const MetroBodyCacheTicket* ticket, bool result, uint64_t cells);
MetroBodyCacheStats MetroBodyCache_stats(void);
void MetroBodyCache_publish(FILE* log, unsigned frame);
void MetroBodyCache_logConfig(FILE* log);

#endif
