#include "metro_controls.h"
#include "metro_body_cache.h"
#include "noop_audio_system.h"
#include "noop_file_system.h"
#include "noop_renderer.h"
#include "runner.h"
#include "vm.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static Instance* find_instance(Runner* runner, const char* name) {
    for (ptrdiff_t i = 0; i < arrlen(runner->instances); i++) {
        Instance* inst = runner->instances[i];
        const char* object_name = runner->dataWin->objt.objects[inst->objectIndex].name;
        if (inst->active && !inst->destroyed && object_name && !strcmp(object_name, name))
            return inst;
    }
    return NULL;
}

static void frame(Runner* runner) {
    Instance* player = find_instance(runner, "objPlayerMouse");
    if (player) {
        runner->mouse->worldPositionOverride = true;
        runner->mouse->worldX = player->x + 64;
        runner->mouse->worldY = player->y;
    }
    Runner_step(runner);
    if (runner->pendingRoom != -1) MetroBodyCache_clear();
    Runner_handlePendingRoomChange(runner);
    Runner_drawPre(runner, 480, 272);
    Runner_beginFrame(runner, 480, 272, 480, 272, 480, 272);
    Runner_drawViews(runner, 480, 272, false);
    Runner_drawPost(runner, 480, 272);
    Runner_drawGUI(runner, 480, 272, 480, 272);
    RunnerKeyboard_beginFrame(runner->keyboard);
    RunnerMouse_beginFrame(runner->mouse);
}

static bool gate_is_complete(VMContext* vm) {
    int var = VM_getOrAllocateVarID(vm, "metro_complete");
    return RValue_toBool(Instance_getSelfVar(vm->globalScopeInstance, var));
}

static void move_for_test(Instance* instance, float x, float y) {
    instance->x = x;
    instance->y = y;
    instance->spatialGridDirty = true;
}

static bool check_combat_and_gate(Runner* runner, VMContext* vm) {
    // The original Create event starts with reload=20.
    for (int i = 0; i < 21; i++) frame(runner);
    Instance* player = find_instance(runner, "objPlayerMouse");
    Instance* enemy = find_instance(runner, "objEnemyMeleeStationary");
    Instance* door = find_instance(runner, "objDoorV");
    Instance* gate = find_instance(runner, "objTransitioner");
    if (!player || !enemy || !door || !gate || !door->solid || door->x != 485 || gate_is_complete(vm)) {
        fputs("Expected original locked door and uncleared Metro exit\n", stderr);
        return false;
    }

    // Position the player for a single controlled encounter with the original
    // attack event, then check the room-clear gate with its threats removed.
    move_for_test(player, enemy->x - 24, enemy->y);
    RunnerMouse_onButtonDown(runner->mouse, GML_MB_LEFT);
    for (int i = 0; i < 12 && !find_instance(runner, "objKnockedOut"); i++) frame(runner);
    RunnerMouse_onButtonUp(runner->mouse, GML_MB_LEFT);
    if (!find_instance(runner, "objKnockedOut") || !find_instance(runner, "objPlayerMouse")) {
        fputs("Original unarmed attack did not knock out the enemy\n", stderr);
        return false;
    }
    int shake_var = VM_getOrAllocateVarID(vm, "shake");
    if (!(RValue_toReal(Instance_getSelfVar(vm->globalScopeInstance, shake_var)) > 0.0)) {
        fputs("Original unarmed attack did not trigger camera shake\n", stderr);
        return false;
    }
    puts("Original unarmed attack knocked out an enemy");

    for (ptrdiff_t i = 0; i < arrlen(runner->instances); i++) {
        Instance* inst = runner->instances[i];
        const char* name = runner->dataWin->objt.objects[inst->objectIndex].name;
        if (inst->active && !inst->destroyed && name &&
            (!strcmp(name, "objEnemyMelee") || !strcmp(name, "objEnemyMeleeStationary") ||
             !strcmp(name, "objKnockedOut") || !strcmp(name, "objESubwayStatic"))) {
            Runner_destroyInstance(runner, inst, false);
        }
    }
    frame(runner);
    gate = find_instance(runner, "objTransitioner");
    player = find_instance(runner, "objPlayerMouse");
    if (!gate || !player || gate->solid) {
        fputs("Exit did not unlock after clearing its threats\n", stderr);
        return false;
    }
    move_for_test(player, gate->x, gate->y);
    frame(runner);
    if (!gate_is_complete(vm)) {
        fputs("Original exit collision did not mark Metro complete\n", stderr);
        return false;
    }
    puts("Cleared Metro exit accepted the player");
    return true;
}

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) return 2;
    DataWinParserOptions options = {
        .parseGen8 = true, .parseOptn = true, .parseSprt = true, .parseBgnd = true,
        .parseSond = true, .parseFont = true, .parseObjt = true, .parseRoom = true,
        .parseScpt = true, .parseGlob = true, .parsePath = true,
        .parseTpag = true, .parseCode = true, .parseVari = true, .parseFunc = true,
        .parseStrg = true, .parseTxtr = true, .lazyLoadTextures = true,
    };
    DataWin* data = DataWin_parse(argv[1], options);
    if (!data || data->gen8.wadVersion != 16 || !data->scpt.count) return 1;
    int body=-1, dead=-1;
    for (uint32_t i=0;i<data->objt.count;i++) {
        if (!strcmp(data->objt.objects[i].name,"objDeadBody")) body=(int)i;
        if (!strcmp(data->objt.objects[i].name,"objPlayerDead")) dead=(int)i;
    }
    MetroBodyCache_init(body,dead,argc==2,false);
    VMContext* vm = VM_create(data);
    Renderer* renderer = NoopRenderer_create();
    FileSystem* fs = NoopFileSystem_create();
    AudioSystem* audio = (AudioSystem*)NoopAudioSystem_create();
    Runner* runner = Runner_create(data, vm, renderer, fs, audio, 0);
    Runner_initFirstRoom(runner);
    Instance* player = find_instance(runner, "objPlayerMouse");
    bool ok = player && !strcmp(runner->currentRoom->name, "rmTrainstationDownstairs") &&
              runner->currentRoom->tileCount == 745 &&
              find_instance(runner, "objDoorV") &&
              find_instance(runner, "objEnemyMeleeStationary");
    if (ok) {
        float initial_x = player->x;
        const GMLCamera* camera = Runner_getCameraForView(runner, 0);
        if (!runner->viewsEnabled || !runner->views[0].enabled || !camera ||
            camera->viewWidth != 480 || camera->viewHeight != 270 ||
            fabsf(camera->viewX + camera->viewWidth * 0.5f - player->x) > 24.0f ||
            fabsf(camera->viewY + camera->viewHeight * 0.5f - player->y) > 24.0f) {
            fputs("Metro did not open with its 480x270 view on the player\n", stderr);
            ok = false;
        }
        float initial_camera_x = camera ? camera->viewX : 0;
        Metro_updateGameMovement(runner->keyboard, PSP_CTRL_CIRCLE, 0);
        for (int i = 0; i < 8; i++) frame(runner);
        Metro_updateGameMovement(runner->keyboard, 0, PSP_CTRL_CIRCLE);
        player = find_instance(runner, "objPlayerMouse");
        if (!player || player->x <= initial_x || !camera || camera->viewX <= initial_camera_x) {
            fputs("Expected the Metro camera to follow movement\n", stderr);
            ok = false;
        } else {
            printf("Metro camera followed movement from %.1f to %.1f\n", initial_camera_x, camera->viewX);
        }
        if (player) printf("Original player moved from %.1f to %.1f\n", initial_x, player->x);
        Metro_updateGameMovement(runner->keyboard, PSP_CTRL_CIRCLE, 0);
        int i;
        for (i = 0; i < 90 && find_instance(runner, "objPlayerMouse"); i++) frame(runner);
        Metro_updateGameMovement(runner->keyboard, 0, PSP_CTRL_CIRCLE);
        player = find_instance(runner, "objPlayerMouse");
        Instance* corpse = find_instance(runner, "objPlayerDead");
        if (player || !corpse) {
            fprintf(stderr, "Stationary enemy failed to kill the player in %d frames\n", i);
            if (player) fprintf(stderr, "Player remained at %.1f,%.1f\n", player->x, player->y);
            ok = false;
        } else {
            printf("Original enemy killed the player at %.1f,%.1f after %d frames\n", corpse->x, corpse->y, i);
            RunnerKeyboard_onKeyDown(runner->keyboard, 'R');
            frame(runner);
            RunnerKeyboard_onKeyUp(runner->keyboard, 'R');
            for (i = 0; i < 8 && !find_instance(runner, "objPlayerMouse"); i++) frame(runner);
            player = find_instance(runner, "objPlayerMouse");
            if (!player || player->x != initial_x || find_instance(runner, "objPlayerDead")) {
                fprintf(stderr, "Restart did not restore the player and clear the corpse (pending=%d)\n",
                        runner->pendingRoom);
                ok = false;
            } else {
                printf("Restart restored player at %.1f,%.1f\n", player->x, player->y);
                ok = check_combat_and_gate(runner, vm) && ok;
            }
        }
    }
    Runner_free(runner);
    renderer->vtable->destroy(renderer);
    audio->vtable->destroy(audio);
    NoopFileSystem_destroy(fs);
    VM_free(vm);
    DataWin_free(data);
    return ok ? 0 : 1;
}
