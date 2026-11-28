// B23 regression test for the Metro pathfinding grid (real gameplay WAD).
//
// 1. global.grid built by scrInitPathFinding must equal the grid GameMaker
//    would build with the original mp_grid_add_instances(global.grid,obj,1)
//    (GameMaker-HTML5 semantics: cells from the bbox, precise test of each
//    cell rectangle). B22 produced an empty grid because the runner treated
//    mp_grid_add_rectangle room coordinates as cell indices.
// 2. An enemy alerted while the player stands behind a wall must reach him
//    without its mask ever overlapping an objWall instance.
//
// Usage: metro_grid_test <metro.win>
#include "collision.h"
#include "metro_body_cache.h"
#include "noop_audio_system.h"
#include "noop_file_system.h"
#include "noop_renderer.h"
#include "runner.h"
#include "spatial_grid.h"
#include "vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static DataWin* data;

static int object_index(const char* name) {
    for (uint32_t i = 0; i < data->objt.count; i++)
        if (data->objt.objects[i].name && !strcmp(data->objt.objects[i].name, name)) return (int)i;
    return -1;
}

static bool live(const Instance* inst) { return inst->active && !inst->destroyed; }

static bool is_a(const Instance* inst, int object) {
    return object >= 0 && VM_isObjectOrDescendant(data, inst->objectIndex, object);
}

// HTML5 Collision_Rectangle(left, top, right, bottom, precise) in collision
// compatibility mode: inclusive integer rectangle, pixel corners sampled.
static bool cell_hits(Runner* runner, Instance* inst, int left, int top, int right, int bottom) {
    if (!Collision_rectOverlapsInstance(runner, inst, left, top, right, bottom)) return false;
    Sprite* sprite = Collision_getSprite(runner->dataWin, inst);
    if (!Collision_hasFrameMasks(sprite)) return true;
    for (int y = top; y <= bottom; y++)
        for (int x = left; x <= right; x++)
            if (Collision_pointInInstance(sprite, inst, x, y)) return true;
    return false;
}

static bool check_grid(Runner* runner, VMContext* vm) {
    static const char* grid_types[] = {
        "objWallBrickH", "objWallBrickV", "objWallHospitalH", "objWallHospitalV",
        "objWallHeavyH", "objWallHeavyV", "objWallSoftH", "objWallSoftV",
        "objEuroPodV", "objEuroPodH", "objEuroPillar", "objTruck", "objWindowH", "objWindowV",
        "objFurniture", "objHighballCurtain", "objGlassPanelH", "objGlassPanelV", NULL,
    };
    static const char* door_types[] = { "objDoorV", "objDoorV2", "objDoorH", "objDoorH2", NULL };

    int grid_var = VM_getOrAllocateVarID(vm, "grid");
    int id = RValue_toInt32(Instance_getSelfVar(vm->globalScopeInstance, grid_var));
    if (id < 0 || id >= (int)arrlen(runner->mpGridPool) || !runner->mpGridPool[id].inUse) {
        fputs("global.grid was not created\n", stderr);
        return false;
    }
    MpGrid* grid = &runner->mpGridPool[id];
    int h = grid->hcells, v = grid->vcells;
    uint8_t* expected = calloc((size_t)h * (size_t)v, 1);
    bool compat = runner->collisionCompatibilityMode;
    double delta = compat ? 0.0 : 0.0001;
    int sources = 0;
    for (ptrdiff_t k = 0; k < arrlen(runner->instances); k++) {
        Instance* inst = runner->instances[k];
        if (!live(inst)) continue;
        bool listed = false;
        for (int t = 0; grid_types[t]; t++) listed |= is_a(inst, object_index(grid_types[t]));
        for (int t = 0; door_types[t]; t++)
            listed |= inst->objectIndex == object_index(door_types[t]) && inst->solid;
        if (!listed) continue;
        sources++;
        InstanceBBox box = Collision_computeBBox(runner, inst);
        double right = compat ? box.right - 1 : box.right;
        double bottom = compat ? box.bottom - 1 : box.bottom;
        int x1 = (int)((box.left + delta - grid->left) / grid->cellWidth);
        int x2 = (int)((right - delta - grid->left) / grid->cellWidth);
        int y1 = (int)((box.top + delta - grid->top) / grid->cellHeight);
        int y2 = (int)((bottom - delta - grid->top) / grid->cellHeight);
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        if (x2 >= h) x2 = h - 1;
        if (y2 >= v) y2 = v - 1;
        for (int i = x1; i <= x2; i++) {
            for (int j = y1; j <= y2; j++) {
                int left = (int)(grid->left + i * grid->cellWidth);
                int top = (int)(grid->top + j * grid->cellHeight);
                if (cell_hits(runner, inst, left, top, left + (int)grid->cellWidth - 1,
                              top + (int)grid->cellHeight - 1))
                    expected[i * v + j] = 1;
            }
        }
    }
    int blocked = 0, wanted = 0, diff = 0;
    for (int i = 0; i < h * v; i++) {
        blocked += grid->cells[i] != 0;
        wanted += expected[i];
        diff += (grid->cells[i] != 0) != expected[i];
    }
    free(expected);
    printf("Pathfinding grid %dx%d from %d instances: blocked=%d expected=%d mismatches=%d\n",
           h, v, sources, blocked, wanted, diff);
    if (!wanted || diff) {
        fputs("Pathfinding grid differs from GameMaker mp_grid_add_instances\n", stderr);
        return false;
    }
    return true;
}

static void frame(Runner* runner, Instance* player) {
    if (player) {
        runner->mouse->worldPositionOverride = true;
        runner->mouse->worldX = player->x + 64;
        runner->mouse->worldY = player->y;
    }
    Runner_step(runner);
    if (runner->pendingRoom != -1) MetroBodyCache_clear();
    Runner_handlePendingRoomChange(runner);
    RunnerKeyboard_beginFrame(runner->keyboard);
    RunnerMouse_beginFrame(runner->mouse);
}

static Instance* first_of(Runner* runner, int object) {
    for (ptrdiff_t k = 0; k < arrlen(runner->instances); k++)
        if (live(runner->instances[k]) && is_a(runner->instances[k], object)) return runner->instances[k];
    return NULL;
}

static Instance* by_id(Runner* runner, uint32_t id) {
    for (ptrdiff_t k = 0; k < arrlen(runner->instances); k++)
        if (runner->instances[k]->instanceId == id && live(runner->instances[k])) return runner->instances[k];
    return NULL;
}

static bool overlaps_wall(Runner* runner, Instance* inst, int wall) {
    InstanceBBox box = Collision_computeBBox(runner, inst);
    for (ptrdiff_t k = 0; k < arrlen(runner->instances); k++) {
        Instance* other = runner->instances[k];
        if (other == inst || !live(other) || !is_a(other, wall)) continue;
        if (Collision_instancesOverlapPrecise(runner, inst, other, box, Collision_computeBBox(runner, other)))
            return true;
    }
    return false;
}

// The enemy placed at 448,400 is chased to a player standing at 424,200 on
// the other side of the corridor wall. B22 walked straight through it.
static bool check_chase(Runner* runner, VMContext* vm) {
    int enemy_object = object_index("objEnemy"), subway = object_index("objESubwayStatic");
    int player_object = object_index("objPlayer"), wall = object_index("objWall");
    Instance* enemy = NULL;
    for (ptrdiff_t k = 0; k < arrlen(runner->instances); k++) {
        Instance* inst = runner->instances[k];
        if (!live(inst) || !(is_a(inst, enemy_object) || is_a(inst, subway))) continue;
        if (!enemy && is_a(inst, enemy_object) && inst->x == 448 && inst->y == 400) {
            enemy = inst;
            continue;
        }
        Runner_destroyInstance(runner, inst, false);
    }
    Instance* player = first_of(runner, player_object);
    if (!enemy || !player) {
        fputs("Expected the original enemy at 448,400 and the player\n", stderr);
        return false;
    }
    uint32_t enemy_id = enemy->instanceId;
    player->x = 424;
    player->y = 200;
    player->xprevious = player->x;
    player->yprevious = player->y;
    SpatialGrid_markInstanceAsDirty(runner->spatialGrid, player);
    Instance_setSelfVar(enemy, VM_getOrAllocateVarID(vm, "alert"), RValue_makeReal(2));
    Instance_setSelfVar(enemy, VM_getOrAllocateVarID(vm, "checkreload"), RValue_makeReal(0));
    int in_wall = 0, frames;
    for (frames = 1; frames <= 600; frames++) {
        frame(runner, player);
        player = first_of(runner, player_object);
        enemy = by_id(runner, enemy_id);
        if (!player || !enemy) break;
        in_wall += overlaps_wall(runner, enemy, wall);
    }
    printf("Chase around the wall: %d frames, %d frames inside walls, player %s\n",
           frames, in_wall, player ? "alive" : "killed");
    if (in_wall) fputs("Enemy mask overlapped a wall while chasing\n", stderr);
    if (player) fputs("Enemy did not reach the player around the wall\n", stderr);
    return !in_wall && !player;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    DataWinParserOptions options = {
        .parseGen8 = true, .parseOptn = true, .parseSprt = true, .parseBgnd = true,
        .parseSond = true, .parseFont = true, .parseObjt = true, .parseRoom = true,
        .parseScpt = true, .parseGlob = true, .parsePath = true,
        .parseTpag = true, .parseCode = true, .parseVari = true, .parseFunc = true,
        .parseStrg = true, .parseTxtr = true, .lazyLoadTextures = true,
    };
    data = DataWin_parse(argv[1], options);
    if (!data || data->gen8.wadVersion != 16) return 1;
    MetroBodyCache_init(object_index("objDeadBody"), object_index("objPlayerDead"), true, false);
    VMContext* vm = VM_create(data);
    Renderer* renderer = NoopRenderer_create();
    FileSystem* fs = NoopFileSystem_create();
    AudioSystem* audio = (AudioSystem*)NoopAudioSystem_create();
    Runner* runner = Runner_create(data, vm, renderer, fs, audio, 0);
    Runner_initFirstRoom(runner);
    bool ok = runner->currentRoom && !strcmp(runner->currentRoom->name, "rmTrainstationDownstairs");
    if (!ok) fputs("Expected rmTrainstationDownstairs\n", stderr);
    ok = ok && check_grid(runner, vm);
    ok = check_chase(runner, vm) && ok;
    Runner_free(runner);
    renderer->vtable->destroy(renderer);
    audio->vtable->destroy(audio);
    NoopFileSystem_destroy(fs);
    VM_free(vm);
    DataWin_free(data);
    puts(ok ? "metro_grid_test passed" : "metro_grid_test FAILED");
    return ok ? 0 : 1;
}
