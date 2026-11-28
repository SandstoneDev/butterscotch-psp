// Test-only oracle: the same original narrow phase with the cache hook excluded.
#undef METRO_BODY_CACHE
#include "collision.h"

bool BodyCache_reference(Runner* runner, Instance* a, Instance* b,
                         InstanceBBox box_a, InstanceBBox box_b) {
    return Collision_instancesOverlapPrecise(runner, a, b, box_a, box_b);
}
