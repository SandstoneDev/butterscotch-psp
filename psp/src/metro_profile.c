#include "metro_profile.h"
#include "data_win.h"

#include <pspgu.h>
#include <pspkernel.h>
#include <stdlib.h>
#include <string.h>

enum {
    MAX_DEPTH = 64, GE_SIGNAL_BASE = 0x4D70, DRAW_OBJECT_SLOTS = 128,
    COLLISION_PAIR_SLOTS = 128, COLLISION_REPORT_ROWS = 6,
};

typedef struct {
    uint32_t start_us, child_us, renderer_us;
    unsigned zone;
    int32_t object, owner, subtype, code, event_type;
} Scope;

typedef struct {
    uint64_t inclusive_us, self_us;
    unsigned calls;
} ZoneTotals;

static const char* const zone_names[METRO_PROF_ZONE_COUNT] = {
    [METRO_PROF_STEP] = "step",
    [METRO_PROF_VM] = "vm",
    [METRO_PROF_AI] = "ai",
    [METRO_PROF_COLLISION] = "collision",
    [METRO_PROF_COLLISION_DISPATCH] = "collision_dispatch",
    [METRO_PROF_PATH] = "path",
    [METRO_PROF_DRAW] = "draw",
    [METRO_PROF_MASK_PAIR] = "mask_pair",
    [METRO_PROF_MASK_LINE] = "mask_line",
    [METRO_PROF_RESTART] = "restart",
};

static const char* const collision_names[METRO_COL_FUNCTION_COUNT] = {
    [METRO_COL_PLACE_FREE] = "place_free",
    [METRO_COL_PLACE_EMPTY] = "place_empty",
    [METRO_COL_PLACE_MEETING] = "place_meeting",
    [METRO_COL_MOVE_BOUNCE_SOLID] = "move_bounce_solid",
    [METRO_COL_MOVE_BOUNCE_ALL] = "move_bounce_all",
    [METRO_COL_MOVE_CONTACT_SOLID] = "move_contact_solid",
    [METRO_COL_MOVE_CONTACT_ALL] = "move_contact_all",
    [METRO_COL_MOVE_OUTSIDE_SOLID] = "move_outside_solid",
    [METRO_COL_MOVE_OUTSIDE_ALL] = "move_outside_all",
    [METRO_COL_LINE] = "collision_line",
    [METRO_COL_RECTANGLE] = "collision_rectangle",
    [METRO_COL_CIRCLE] = "collision_circle",
    [METRO_COL_ELLIPSE] = "collision_ellipse",
    [METRO_COL_POINT] = "collision_point",
    [METRO_COL_INSTANCE_PLACE] = "instance_place",
    [METRO_COL_INSTANCE_POSITION] = "instance_position",
    [METRO_COL_POSITION_MEETING] = "position_meeting",
};

typedef struct {
    int32_t object;
    unsigned function, us, calls;
} CollisionCost;

typedef struct {
    CollisionCost window;
    unsigned tick, tick_us, tick_calls;
} CollisionPair;

static bool enabled;
static bool detailed;
static int32_t enemy_base = -1;
static Scope stack[MAX_DEPTH];
static unsigned depth, skipped_scopes;
static unsigned scope_clock_calls;
static ZoneTotals totals[METRO_PROF_ZONE_COUNT];
static volatile bool ge_armed, ge_finished;
static volatile unsigned ge_mask;
static volatile uint32_t ge_mark_us[METRO_GE_MARK_COUNT], ge_finish_us;
static uint64_t ge_pass_us[METRO_GE_MARK_COUNT], ge_span_us;
static unsigned ge_frames, ge_missing;
static bool split_sample;
static struct {
    uint64_t query_previous, dispatch_previous;
    uint32_t peak_us, peak_query_us, peak_dispatch_us;
    unsigned peak_tick, ticks, untracked, direct_meetings, deferred_meeting_syncs;
    CollisionPair pairs[COLLISION_PAIR_SLOTS];
    CollisionCost peak_parts[COLLISION_REPORT_ROWS];
} collision_window;
static unsigned draw_event_depth;
static const DataWin* profile_data;
static const char* object_name(int32_t id);
static unsigned object_samples, untracked_objects;
static struct DrawObjectTotals {
    int32_t object, owner, subtype;
    uint64_t vm_us, native_us, renderer_us;
    unsigned vm_calls, native_calls;
} objects[DRAW_OBJECT_SLOTS];
static struct {
    uint64_t total_us, gml_us, native_us, build_us, texture_us, hud_us;
    unsigned samples, gml_calls, native_calls, build_calls, texture_calls;
} draw_split;

typedef struct {
    unsigned tick, frame, room_tick, buttons, total_us, restart_us, clock_calls;
    unsigned ai_incl_us, ai_self_us, query_incl_us, dispatch_incl_us, mask_pair_us, mask_line_us;
    bool sampled, alive_before, alive_after;
} StepTick;
typedef struct {
    unsigned tick, us, self_us, cells, zone;
    int32_t object, other, code, event_type;
} StepCost;
static bool step_active, step_sample;
static StepTick step_tick;
static ZoneTotals step_before[METRO_PROF_ZONE_COUNT];
static unsigned step_clock_before;
static struct {
    unsigned ticks, sampled, restarts, clock_calls;
    uint64_t total_us, restart_us, ai_us, ai_self_us, query_us, dispatch_us, pair_us, line_us, mask_cells;
    StepTick peak, sampled_peak, restart_peak;
    StepCost mask_peak, vm_peak, ai_peak;
} step_window;

static uint32_t scope_clock(void) {
    scope_clock_calls++;
    return sceKernelGetSystemTimeLow();
}

bool MetroProf_isStepSample(void) {
    return enabled && step_active && step_sample;
}

int32_t MetroProf_enemyBase(void) { return enemy_base; }

void MetroProf_startStep(unsigned tick, unsigned frame, unsigned room_tick, unsigned buttons, bool alive) {
    if (!enabled) return;
    step_active = true;
    // Rotate the sampling phase every 64 ticks, without touching game RNG.
    step_sample = detailed || (tick - 1) % 4 == ((tick - 1) / 64) % 4;
    step_tick = (StepTick){.tick=tick, .frame=frame, .room_tick=room_tick,
                           .buttons=buttons, .alive_before=alive, .sampled=step_sample};
    memcpy(step_before, totals, sizeof(step_before));
    step_clock_before = scope_clock_calls;
}

static unsigned step_delta(unsigned zone, bool self) {
    return (unsigned)(self ? totals[zone].self_us - step_before[zone].self_us :
                            totals[zone].inclusive_us - step_before[zone].inclusive_us);
}

void MetroProf_finishStep(bool alive) {
    if (!enabled || !step_active) return;
    step_tick.alive_after = alive;
    step_tick.total_us = step_delta(METRO_PROF_STEP, false);
    step_tick.restart_us = step_delta(METRO_PROF_RESTART, false);
    step_tick.clock_calls = scope_clock_calls - step_clock_before;
    step_window.ticks++;
    step_window.total_us += step_tick.total_us;
    step_window.clock_calls += step_tick.clock_calls;
    step_window.restart_us += step_tick.restart_us;
    if (totals[METRO_PROF_RESTART].calls != step_before[METRO_PROF_RESTART].calls) {
        step_window.restarts += totals[METRO_PROF_RESTART].calls - step_before[METRO_PROF_RESTART].calls;
        if (!step_window.restart_peak.tick || step_tick.restart_us > step_window.restart_peak.restart_us)
            step_window.restart_peak = step_tick;
    }
    if (step_sample) {
        step_tick.ai_incl_us = step_delta(METRO_PROF_AI, false);
        step_tick.ai_self_us = step_delta(METRO_PROF_AI, true);
        step_tick.query_incl_us = step_delta(METRO_PROF_COLLISION, false);
        step_tick.dispatch_incl_us = step_delta(METRO_PROF_COLLISION_DISPATCH, false);
        step_tick.mask_pair_us = step_delta(METRO_PROF_MASK_PAIR, false);
        step_tick.mask_line_us = step_delta(METRO_PROF_MASK_LINE, false);
        step_window.sampled++;
        step_window.ai_us += step_tick.ai_incl_us;
        step_window.ai_self_us += step_tick.ai_self_us;
        step_window.query_us += step_tick.query_incl_us;
        step_window.dispatch_us += step_tick.dispatch_incl_us;
        step_window.pair_us += step_tick.mask_pair_us;
        step_window.line_us += step_tick.mask_line_us;
        if (!step_window.sampled_peak.tick || step_tick.total_us > step_window.sampled_peak.total_us)
            step_window.sampled_peak = step_tick;
    }
    // Store context after collecting sampled fields (including on restart ticks).
    if (step_tick.restart_us && step_window.restart_peak.tick == step_tick.tick)
        step_window.restart_peak = step_tick;
    if (!step_window.peak.tick || step_tick.total_us > step_window.peak.total_us)
        step_window.peak = step_tick;
    step_active = false;
}

void MetroProf_beginAI(int32_t object) {
    MetroProf_begin(METRO_PROF_AI);
    if (enabled && depth && depth <= MAX_DEPTH) stack[depth - 1].object = object;
}

void MetroProf_tagStepVm(int32_t code, int32_t event_type) {
    if (enabled && step_active && depth && depth <= MAX_DEPTH) {
        stack[depth - 1].code = code;
        stack[depth - 1].event_type = event_type;
    }
}

MetroMaskScope MetroProf_enterMask(unsigned zone, int32_t object, int32_t other) {
    if ((!MetroProf_isStepSample() && !MetroProf_isDetailed()) || depth >= MAX_DEPTH)
        return (MetroMaskScope){0};
    MetroProf_begin(zone);
    stack[depth - 1].object = object;
    stack[depth - 1].owner = other;
    return (MetroMaskScope){.active=true};
}

void MetroProf_leaveMask(MetroMaskScope* scope) {
    if (!scope->active) return;
    stack[depth - 1].subtype = (int32_t)scope->cells;
    MetroProf_end();
}

void MetroProf_begin(unsigned zone) {
    if (!enabled) return;
    if (zone == METRO_PROF_STEP) {
        collision_window.query_previous = totals[METRO_PROF_COLLISION].inclusive_us;
        collision_window.dispatch_previous = totals[METRO_PROF_COLLISION_DISPATCH].self_us;
    }
    if (depth < MAX_DEPTH) {
        stack[depth] = (Scope){.start_us = scope_clock(), .zone = zone, .code=-1};
    } else {
        skipped_scopes++;
    }
    depth++;
}

void MetroProf_beginCollision(MetroCollisionFunction function, int32_t object) {
    MetroProf_begin(METRO_PROF_COLLISION);
    if (enabled && depth <= MAX_DEPTH) {
        stack[depth - 1].object = object;
        stack[depth - 1].subtype = function;
    }
}

static void record_collision_pair(const Scope* scope, unsigned us) {
    unsigned function = (unsigned)scope->subtype;
    unsigned index = ((uint32_t)scope->object * 29u + function * 11u) % COLLISION_PAIR_SLOTS;
    unsigned tick = collision_window.ticks + 1;
    for (unsigned probe = 0; probe < COLLISION_PAIR_SLOTS; probe++) {
        CollisionPair* pair = &collision_window.pairs[(index + probe) % COLLISION_PAIR_SLOTS];
        CollisionCost* window = &pair->window;
        if (!window->calls) {
            window->object = scope->object;
            window->function = function;
        } else if (window->object != scope->object || window->function != function) {
            continue;
        }
        window->us += us;
        window->calls++;
        if (pair->tick != tick) {
            pair->tick = tick;
            pair->tick_us = pair->tick_calls = 0;
        }
        pair->tick_us += us;
        pair->tick_calls++;
        return;
    }
    collision_window.untracked++;
}

static void rank_collisions(unsigned tick, CollisionCost parts[COLLISION_REPORT_ROWS]) {
    memset(parts, 0, COLLISION_REPORT_ROWS * sizeof(*parts));
    for (unsigned i = 0; i < COLLISION_PAIR_SLOTS; i++) {
        const CollisionPair* pair = &collision_window.pairs[i];
        CollisionCost cost = pair->window;
        if (tick) {
            if (pair->tick != tick) continue;
            cost.us = pair->tick_us;
            cost.calls = pair->tick_calls;
        }
        if (!cost.calls) continue;
        for (unsigned rank = 0; rank < COLLISION_REPORT_ROWS; rank++) {
            if (cost.us < parts[rank].us ||
                (cost.us == parts[rank].us && cost.calls <= parts[rank].calls)) continue;
            memmove(parts + rank + 1, parts + rank, (COLLISION_REPORT_ROWS - rank - 1) * sizeof(*parts));
            parts[rank] = cost;
            break;
        }
    }
}

void MetroProf_sampleDraw(unsigned frame) {
    split_sample = enabled && detailed && frame % METRO_DRAW_SAMPLE_PERIOD == 0;
}

static void tag_draw_event(int32_t object, int32_t owner, int32_t subtype) {
    draw_event_depth = depth;
    Scope* scope = &stack[depth - 1];
    scope->object = object;
    scope->owner = owner;
    scope->subtype = subtype;
}

void MetroProf_beginVm(bool draw_event, int32_t object, int32_t owner, int32_t subtype) {
    MetroProf_begin(METRO_PROF_VM);
    if (step_active && depth && depth <= MAX_DEPTH) {
        stack[depth - 1].object = object;
        stack[depth - 1].owner = owner;
        stack[depth - 1].subtype = subtype;
    }
    if (split_sample && draw_event && depth && depth <= MAX_DEPTH &&
        stack[0].zone == METRO_PROF_DRAW) tag_draw_event(object, owner, subtype);
}

bool MetroProf_enterDrawRegion(MetroDrawRegion region) {
    if (!split_sample || !depth || depth >= MAX_DEPTH || stack[0].zone != METRO_PROF_DRAW ||
        stack[depth - 1].zone == (unsigned)region)
        return false;
    MetroProf_begin(region);
    return true;
}

bool MetroProf_enterNativeDraw(int32_t object, int32_t owner, int32_t subtype) {
    if (draw_event_depth || !MetroProf_enterDrawRegion(METRO_DRAW_NATIVE)) return false;
    tag_draw_event(object, owner, subtype);
    return true;
}

static void record_draw_event(const Scope* scope, uint32_t elapsed, bool native) {
    uint32_t own = elapsed > scope->renderer_us ? elapsed - scope->renderer_us : 0;
    if (native) {
        draw_split.native_us += own;
        draw_split.native_calls++;
    } else {
        draw_split.gml_us += own;
        draw_split.gml_calls++;
    }
    unsigned index = ((uint32_t)scope->object * 29u + (uint32_t)scope->owner * 11u +
                      (uint32_t)scope->subtype) % DRAW_OBJECT_SLOTS;
    for (unsigned probe = 0; probe < DRAW_OBJECT_SLOTS; probe++) {
        struct DrawObjectTotals* entry = &objects[(index + probe) % DRAW_OBJECT_SLOTS];
        if (!entry->vm_calls && !entry->native_calls) {
            entry->object = scope->object;
            entry->owner = scope->owner;
            entry->subtype = scope->subtype;
        } else if (entry->object != scope->object || entry->owner != scope->owner ||
                   entry->subtype != scope->subtype) {
            continue;
        }
        entry->renderer_us += scope->renderer_us;
        if (native) {
            entry->native_us += own;
            entry->native_calls++;
        } else {
            entry->vm_us += own;
            entry->vm_calls++;
        }
        return;
    }
    untracked_objects++;
}

void MetroProf_end(void) {
    if (!enabled || !depth) return;
    if (--depth >= MAX_DEPTH) return;
    const Scope* scope = &stack[depth];
    uint32_t elapsed = scope_clock() - scope->start_us;
    if (step_active && step_sample) {
        StepCost cost = {.tick=step_tick.tick, .us=elapsed, .zone=scope->zone,
            .self_us=elapsed > scope->child_us ? elapsed - scope->child_us : 0,
            .object=scope->object, .other=scope->owner, .code=scope->code, .event_type=scope->event_type};
        if (scope->zone == METRO_PROF_MASK_PAIR || scope->zone == METRO_PROF_MASK_LINE) {
            cost.cells = (unsigned)scope->subtype;
            step_window.mask_cells += cost.cells;
            if (!step_window.mask_peak.tick || elapsed > step_window.mask_peak.us) step_window.mask_peak = cost;
        } else if (scope->zone == METRO_PROF_VM) {
            if (!step_window.vm_peak.tick || elapsed > step_window.vm_peak.us) step_window.vm_peak = cost;
        } else if (scope->zone == METRO_PROF_AI) {
            if (!step_window.ai_peak.tick || elapsed > step_window.ai_peak.us) step_window.ai_peak = cost;
        }
    }
    switch (scope->zone) {
        case METRO_DRAW_GE_BUILD:
            draw_split.build_us += elapsed > scope->child_us ? elapsed - scope->child_us : 0;
            draw_split.build_calls++;
            if (draw_event_depth) stack[draw_event_depth - 1].renderer_us += elapsed;
            return;
        case METRO_DRAW_TEXTURE:
            draw_split.texture_us += elapsed;
            draw_split.texture_calls++;
            if (depth && stack[depth - 1].zone == METRO_DRAW_GE_BUILD)
                stack[depth - 1].child_us += elapsed;
            return;
        case METRO_DRAW_HUD:
            draw_split.hud_us += elapsed;
            return;
        case METRO_DRAW_NATIVE:
            record_draw_event(scope, elapsed, true);
            draw_event_depth = 0;
            return;
    }
    if (split_sample && scope->zone == METRO_PROF_DRAW) {
        draw_split.total_us += elapsed;
        draw_split.samples++;
        object_samples++;
    }
    if (draw_event_depth == depth + 1 && scope->zone == METRO_PROF_VM) {
        record_draw_event(scope, elapsed, false);
        draw_event_depth = 0;
    }
    if (scope->zone == METRO_PROF_COLLISION && depth && stack[0].zone == METRO_PROF_STEP)
        record_collision_pair(scope, elapsed);
    ZoneTotals* total = &totals[scope->zone];
    total->inclusive_us += elapsed;
    total->self_us += elapsed > scope->child_us ? elapsed - scope->child_us : 0;
    total->calls++;
    if (depth) stack[depth - 1].child_us += elapsed;
}

void MetroProf_sampleCollision(unsigned tick) {
    if (!enabled || (!detailed && !MetroProf_isStepSample())) return;
    uint64_t query_total = totals[METRO_PROF_COLLISION].inclusive_us;
    uint64_t dispatch_total = totals[METRO_PROF_COLLISION_DISPATCH].self_us;
    uint32_t query_us = (uint32_t)(query_total - collision_window.query_previous);
    uint32_t dispatch_us = (uint32_t)(dispatch_total - collision_window.dispatch_previous);
    unsigned stamp = ++collision_window.ticks;
    if (stamp == 1 || query_us + dispatch_us > collision_window.peak_us) {
        collision_window.peak_us = query_us + dispatch_us;
        collision_window.peak_query_us = query_us;
        collision_window.peak_dispatch_us = dispatch_us;
        collision_window.peak_tick = tick;
        rank_collisions(stamp, collision_window.peak_parts);
    }
}

void MetroProf_deferMeetingSync(void) {
    collision_window.deferred_meeting_syncs++;
}

void MetroProf_directMeeting(void) {
    collision_window.direct_meetings++;
}

void MetroProf_setDetailed(bool active) {
    detailed = active;
}

bool MetroProf_isDetailed(void) {
    return enabled && detailed;
}

static void on_signal(int id) {
    unsigned mark = (unsigned)id - GE_SIGNAL_BASE;
    if (ge_armed && mark < METRO_GE_MARK_COUNT) {
        ge_mark_us[mark] = sceKernelGetSystemTimeLow();
        ge_mask |= 1u << mark;
    }
}

static void on_finish(int id) {
    (void)id;
    if (ge_armed) {
        ge_finish_us = sceKernelGetSystemTimeLow();
        ge_finished = true;
    }
}

void MetroProf_init(bool active, const DataWin* data) {
    enabled = active;
    if (!enabled) return;
    profile_data = data;
    enemy_base = -1;
    if (data) for (unsigned i = 0; i < data->objt.count; i++) {
        const char* name = data->objt.objects[i].name;
        if (name && !strcmp(name, "objEnemy")) { enemy_base = (int32_t)i; break; }
    }
    sceGuSetCallback(GU_CALLBACK_SIGNAL, on_signal);
    sceGuSetCallback(GU_CALLBACK_FINISH, on_finish);
}

void MetroProf_stop(void) {
    if (!enabled) return;
    ge_armed = false;
    sceGuSetCallback(GU_CALLBACK_SIGNAL, NULL);
    sceGuSetCallback(GU_CALLBACK_FINISH, NULL);
    enabled = false;
}

void MetroProf_beginGe(void) {
    if (!enabled) return;
    ge_mask = 0;
    ge_finished = false;
    ge_armed = true;
    MetroProf_markGe(METRO_GE_PRE);
}

void MetroProf_markGe(MetroProfileGeMark mark) {
    if (enabled) sceGuSignal(GU_BEHAVIOR_CONTINUE, GE_SIGNAL_BASE + mark);
}

void MetroProf_endGe(void) {
    if (!enabled) return;
    ge_armed = false;
    if (!ge_finished || ge_mask != (1u << METRO_GE_MARK_COUNT) - 1u) {
        ge_missing++;
        return;
    }
    uint32_t finish = ge_finish_us;
    ge_span_us += finish - ge_mark_us[0];
    for (unsigned i = 0; i < METRO_GE_MARK_COUNT; i++) {
        uint32_t next = i + 1 < METRO_GE_MARK_COUNT ? ge_mark_us[i + 1] : finish;
        ge_pass_us[i] += next - ge_mark_us[i];
    }
    ge_frames++;
}

static void publish_step_peak(FILE* log, unsigned frame, const char* kind, const StepTick* tick) {
    if (!tick->tick) return;
    fprintf(log, "event=step_peak frame=%u kind=%s tick=%u present=%u room_tick=%u buttons=%x sampled=%d "
        "alive_before=%d alive_after=%d total_us=%u restart_us=%u clock_calls=%u "
        "ai_incl_us=%lld ai_self_us=%lld query_incl_us=%lld dispatch_incl_us=%lld mask_pair_us=%lld mask_line_us=%lld\n",
        frame, kind, tick->tick, tick->frame, tick->room_tick, tick->buttons, tick->sampled,
        tick->alive_before, tick->alive_after, tick->total_us, tick->restart_us, tick->clock_calls,
        tick->sampled ? (long long)tick->ai_incl_us : -1LL,
        tick->sampled ? (long long)tick->ai_self_us : -1LL,
        tick->sampled ? (long long)tick->query_incl_us : -1LL,
        tick->sampled ? (long long)tick->dispatch_incl_us : -1LL,
        tick->sampled ? (long long)tick->mask_pair_us : -1LL,
        tick->sampled ? (long long)tick->mask_line_us : -1LL);
}

static void publish_step(FILE* log, unsigned frame) {
    if (!step_window.ticks) return;
    fprintf(log, "event=step_window frame=%u ticks=%u sampled=%u total_us=%llu step_max_us=%u "
        "restart_us=%llu restarts=%u ai_incl_us=%llu ai_self_us=%llu query_incl_us=%llu "
        "dispatch_incl_us=%llu mask_pair_us=%llu mask_line_us=%llu mask_cells=%llu clock_calls=%u\n",
        frame, step_window.ticks, step_window.sampled, (unsigned long long)step_window.total_us,
        step_window.peak.total_us, (unsigned long long)step_window.restart_us, step_window.restarts,
        (unsigned long long)step_window.ai_us, (unsigned long long)step_window.ai_self_us,
        (unsigned long long)step_window.query_us, (unsigned long long)step_window.dispatch_us,
        (unsigned long long)step_window.pair_us, (unsigned long long)step_window.line_us,
        (unsigned long long)step_window.mask_cells, step_window.clock_calls);
    publish_step_peak(log, frame, "all", &step_window.peak);
    publish_step_peak(log, frame, "sampled", &step_window.sampled_peak);
    publish_step_peak(log, frame, "restart", &step_window.restart_peak);
    const StepCost* mask = &step_window.mask_peak;
    if (mask->tick) fprintf(log, "event=step_mask_peak frame=%u tick=%u kind=%s object=%s other=%s cells=%u us=%u\n",
        frame, mask->tick, mask->zone == METRO_PROF_MASK_PAIR ? "pair" : "line",
        object_name(mask->object), object_name(mask->other), mask->cells, mask->us);
    const StepCost* vm = &step_window.vm_peak;
    if (vm->tick) fprintf(log, "event=step_vm_peak frame=%u tick=%u object=%s owner=%s code=%d event_type=%d us=%u self_us=%u\n",
        frame, vm->tick, object_name(vm->object), object_name(vm->other), vm->code, vm->event_type, vm->us, vm->self_us);
    const StepCost* ai = &step_window.ai_peak;
    if (ai->tick) fprintf(log, "event=step_ai_peak frame=%u tick=%u object=%s incl_us=%u self_us=%u\n",
        frame, ai->tick, object_name(ai->object), ai->us, ai->self_us);
    memset(&step_window, 0, sizeof(step_window));
}

void MetroProf_publish(FILE* log, unsigned frame, unsigned frames) {
    if (!log || !frames) return;
    publish_step(log, frame);
    for (unsigned i = 0; i < METRO_PROF_ZONE_COUNT; i++) {
        if (!detailed && i != METRO_PROF_STEP && i != METRO_PROF_DRAW) continue;
        const ZoneTotals* t = &totals[i];
        fprintf(log, "event=prof_zone frame=%u zone=%s incl_avg_us=%u self_avg_us=%u calls=%u\n",
                frame, zone_names[i], (unsigned)(t->inclusive_us / frames),
                (unsigned)(t->self_us / frames), t->calls);
    }
    if (collision_window.ticks) {
        fprintf(log, "event=prof_collision_grid frame=%u direct_meetings=%u deferred_meeting_syncs=%u\n",
                frame, collision_window.direct_meetings, collision_window.deferred_meeting_syncs);
        fprintf(log, "event=prof_collision_peak frame=%u ticks=%u tick=%u total_us=%u query_us=%u dispatch_us=%u untracked=%u\n",
                frame, collision_window.ticks, collision_window.peak_tick, collision_window.peak_us,
                collision_window.peak_query_us, collision_window.peak_dispatch_us, collision_window.untracked);
        CollisionCost window_parts[COLLISION_REPORT_ROWS];
        rank_collisions(0, window_parts);
        for (unsigned rank = 0; rank < COLLISION_REPORT_ROWS; rank++) {
            const CollisionCost* peak = &collision_window.peak_parts[rank];
            const CollisionCost* window = &window_parts[rank];
            if (peak->calls) {
                fprintf(log, "event=prof_collision_peak_part frame=%u tick=%u rank=%u fn=%s object=%s calls=%u us=%u\n",
                        frame, collision_window.peak_tick, rank + 1, collision_names[peak->function],
                        object_name(peak->object), peak->calls, peak->us);
            }
            if (window->calls) {
                fprintf(log, "event=prof_collision_pair frame=%u rank=%u fn=%s object=%s calls=%u us=%u\n",
                        frame, rank + 1, collision_names[window->function],
                        object_name(window->object), window->calls, window->us);
            }
        }
        memset(&collision_window, 0, sizeof(collision_window));
    }
    unsigned n = ge_frames ? ge_frames : 1;
    fprintf(log, "event=prof_ge frame=%u samples=%u missing=%u span_avg_us=%u pre_avg_us=%u "
                 "room_avg_us=%u gui_avg_us=%u reticle_avg_us=%u skipped_scopes=%u\n",
            frame, ge_frames, ge_missing, (unsigned)(ge_span_us / n),
            (unsigned)(ge_pass_us[METRO_GE_PRE] / n), (unsigned)(ge_pass_us[METRO_GE_ROOM] / n),
            (unsigned)(ge_pass_us[METRO_GE_GUI] / n), (unsigned)(ge_pass_us[METRO_GE_RETICLE] / n),
            skipped_scopes);
    if (draw_split.samples) {
        unsigned samples = draw_split.samples;
        uint64_t known = draw_split.gml_us + draw_split.native_us + draw_split.build_us +
                         draw_split.texture_us + draw_split.hud_us;
        uint64_t other = draw_split.total_us > known ? draw_split.total_us - known : 0;
        fprintf(log, "event=prof_draw_split frame=%u samples=%u total_avg_us=%u gml_avg_us=%u "
                     "ge_build_avg_us=%u texture_avg_us=%u hud_avg_us=%u other_avg_us=%u "
                     "gml_calls=%u ge_build_calls=%u texture_calls=%u native_avg_us=%u native_calls=%u\n",
                frame, samples, (unsigned)(draw_split.total_us / samples),
                (unsigned)(draw_split.gml_us / samples), (unsigned)(draw_split.build_us / samples),
                (unsigned)(draw_split.texture_us / samples), (unsigned)(draw_split.hud_us / samples),
                (unsigned)(other / samples), draw_split.gml_calls, draw_split.build_calls, draw_split.texture_calls,
                (unsigned)(draw_split.native_us / samples), draw_split.native_calls);
    }
    memset(&draw_split, 0, sizeof(draw_split));
    memset(totals, 0, sizeof(totals));
    memset(ge_pass_us, 0, sizeof(ge_pass_us));
    ge_span_us = 0;
    ge_frames = ge_missing = skipped_scopes = 0;
}

static int object_cost_desc(const void* a, const void* b) {
    const struct DrawObjectTotals* left = *(const struct DrawObjectTotals* const*)a;
    const struct DrawObjectTotals* right = *(const struct DrawObjectTotals* const*)b;
    uint64_t l = left->vm_us + left->native_us, r = right->vm_us + right->native_us;
    return (r > l) - (r < l);
}

static const char* object_name(int32_t id) {
    if (!profile_data || id < 0 || (uint32_t)id >= profile_data->objt.count ||
        !profile_data->objt.objects[id].name) return "-";
    return profile_data->objt.objects[id].name;
}

void MetroProf_publishDrawObjects(FILE* log) {
    if (!log || !object_samples) return;
    const struct DrawObjectTotals* ranked[DRAW_OBJECT_SLOTS];
    unsigned count = 0;
    for (unsigned i = 0; i < DRAW_OBJECT_SLOTS; i++) {
        if (objects[i].vm_calls || objects[i].native_calls) ranked[count++] = &objects[i];
    }
    qsort(ranked, count, sizeof(*ranked), object_cost_desc);
    fprintf(log, "event=prof_draw_objects samples=%u keys=%u untracked=%u\n",
            object_samples, count, untracked_objects);
    for (unsigned i = 0; i < count; i++) {
        const struct DrawObjectTotals* t = ranked[i];
        fprintf(log, "event=prof_draw_object rank=%u object=%s owner=%s subtype=%d vm_calls=%u native_calls=%u "
                     "vm_us=%llu native_us=%llu renderer_us=%llu\n",
                i + 1, object_name(t->object), object_name(t->owner), (int)t->subtype,
                t->vm_calls, t->native_calls, (unsigned long long)t->vm_us,
                (unsigned long long)t->native_us, (unsigned long long)t->renderer_us);
    }
}
