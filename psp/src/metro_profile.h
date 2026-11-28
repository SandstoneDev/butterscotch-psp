#ifndef METRO_PROFILE_H
#define METRO_PROFILE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    METRO_PROF_STEP,
    METRO_PROF_VM,
    METRO_PROF_AI,
    METRO_PROF_COLLISION,
    METRO_PROF_COLLISION_DISPATCH,
    METRO_PROF_PATH,
    METRO_PROF_DRAW,
    METRO_PROF_MASK_PAIR,
    METRO_PROF_MASK_LINE,
    METRO_PROF_RESTART,
    METRO_PROF_ZONE_COUNT,
} MetroProfileZone;

typedef enum {
    METRO_GE_PRE,
    METRO_GE_ROOM,
    METRO_GE_GUI,
    METRO_GE_RETICLE,
    METRO_GE_MARK_COUNT,
} MetroProfileGeMark;

enum { METRO_DRAW_SAMPLE_PERIOD = 4 };
typedef enum {
    METRO_DRAW_GE_BUILD = METRO_PROF_ZONE_COUNT,
    METRO_DRAW_TEXTURE,
    METRO_DRAW_HUD,
    METRO_DRAW_NATIVE,
} MetroDrawRegion;

typedef struct DataWin DataWin;

typedef enum {
    METRO_COL_PLACE_FREE,
    METRO_COL_PLACE_EMPTY,
    METRO_COL_PLACE_MEETING,
    METRO_COL_MOVE_BOUNCE_SOLID,
    METRO_COL_MOVE_BOUNCE_ALL,
    METRO_COL_MOVE_CONTACT_SOLID,
    METRO_COL_MOVE_CONTACT_ALL,
    METRO_COL_MOVE_OUTSIDE_SOLID,
    METRO_COL_MOVE_OUTSIDE_ALL,
    METRO_COL_LINE,
    METRO_COL_RECTANGLE,
    METRO_COL_CIRCLE,
    METRO_COL_ELLIPSE,
    METRO_COL_POINT,
    METRO_COL_INSTANCE_PLACE,
    METRO_COL_INSTANCE_POSITION,
    METRO_COL_POSITION_MEETING,
    METRO_COL_FUNCTION_COUNT,
} MetroCollisionFunction;

void MetroProf_begin(unsigned zone);
void MetroProf_beginCollision(MetroCollisionFunction function, int32_t object);
void MetroProf_beginVm(bool draw_event, int32_t object, int32_t owner, int32_t subtype);
void MetroProf_end(void);
void MetroProf_sampleDraw(unsigned frame);
void MetroProf_sampleCollision(unsigned tick);
void MetroProf_deferMeetingSync(void);
void MetroProf_directMeeting(void);
bool MetroProf_enterDrawRegion(MetroDrawRegion region);
bool MetroProf_enterNativeDraw(int32_t object, int32_t owner, int32_t subtype);
void MetroProf_init(bool enabled, const DataWin* data);
void MetroProf_setDetailed(bool active);
bool MetroProf_isDetailed(void);
bool MetroProf_isStepSample(void);
int32_t MetroProf_enemyBase(void);
void MetroProf_startStep(unsigned tick, unsigned frame, unsigned room_tick, unsigned buttons, bool alive);
void MetroProf_finishStep(bool alive);
void MetroProf_beginAI(int32_t object);
void MetroProf_tagStepVm(int32_t code, int32_t event_type);
typedef struct { bool active; unsigned cells; } MetroMaskScope;
MetroMaskScope MetroProf_enterMask(unsigned zone, int32_t object, int32_t other);
void MetroProf_leaveMask(MetroMaskScope* scope);
void MetroProf_stop(void);
void MetroProf_beginGe(void);
void MetroProf_markGe(MetroProfileGeMark mark);
void MetroProf_endGe(void);
void MetroProf_publish(FILE* log, unsigned frame, unsigned frames);
void MetroProf_publishDrawObjects(FILE* log);

static inline void MetroProf_leaveDrawRegion(bool* active) {
    if (*active) MetroProf_end();
}

#define METRO_DRAW_SCOPE(region) \
    bool metro_draw_scope __attribute__((cleanup(MetroProf_leaveDrawRegion))) = MetroProf_enterDrawRegion(region)

#ifdef METRO_PROFILE
static inline unsigned MetroProf_enterScope(unsigned zone) {
    if (!MetroProf_isDetailed() && !MetroProf_isStepSample()) return METRO_PROF_ZONE_COUNT;
    MetroProf_begin(zone);
    return zone;
}

static inline void MetroProf_leaveScope(unsigned* zone) {
    if (*zone < METRO_PROF_ZONE_COUNT) MetroProf_end();
}

static inline unsigned MetroProf_enterCollision(MetroCollisionFunction function, int32_t object) {
    if (!MetroProf_isDetailed() && !MetroProf_isStepSample()) return METRO_PROF_ZONE_COUNT;
    MetroProf_beginCollision(function, object);
    return METRO_PROF_COLLISION;
}
#define METRO_PROFILE_SCOPE(zone) \
    unsigned metro_profile_scope __attribute__((cleanup(MetroProf_leaveScope))) = MetroProf_enterScope(zone)
#define METRO_COLLISION_SCOPE(function, instance) \
    const Instance* metro_collision_instance = (instance); \
    unsigned metro_profile_scope __attribute__((cleanup(MetroProf_leaveScope))) = \
        MetroProf_enterCollision((function), metro_collision_instance ? metro_collision_instance->objectIndex : -1)
#define METRO_MASK_SCOPE(zone, object, other) \
    MetroMaskScope metro_mask_scope __attribute__((cleanup(MetroProf_leaveMask))) = \
        MetroProf_enterMask((zone), (object), (other))
#define METRO_MASK_CELL() (metro_mask_scope.cells++)
#else
#define METRO_PROFILE_SCOPE(zone) ((void)(zone))
#define METRO_COLLISION_SCOPE(function, instance) ((void)0)
#define METRO_MASK_SCOPE(zone, object, other) ((void)0)
#define METRO_MASK_CELL() ((void)0)
#endif

#endif
