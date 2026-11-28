#include "metro_controls.h"
#include "noop_audio_system.h"
#include "noop_file_system.h"
#include "noop_renderer.h"
#include "runner.h"
#include "vm.h"

#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int draw_count, tile_count, expected_tiles;
static bool saw_floor_tile;
static float last_x;
static float last_y;

static void record_sprite(Renderer* renderer, int32_t page, float x, float y,
                          float origin_x, float origin_y, float scale_x,
                          float scale_y, float angle, uint32_t color, float alpha) {
    (void)renderer; (void)origin_x; (void)origin_y; (void)scale_x;
    (void)scale_y; (void)angle; (void)color; (void)alpha;
    if (page == 0) {
        draw_count++;
        last_x = x;
        last_y = y;
    }
}

static void record_tile(Renderer* renderer, int32_t page, float src_x, float src_y,
                        float src_w, float src_h, float x, float y, float scale_x,
                        float scale_y, float angle, float pivot_x, float pivot_y,
                        uint32_t color, float alpha) {
    (void)angle; (void)pivot_x; (void)pivot_y;
    if (page <= 0 || (uint32_t)page >= renderer->dataWin->tpag.count) return;
    const TexturePageItem* item = &renderer->dataWin->tpag.items[page];
    if (src_x != 0 || src_y != 0 || src_w != item->sourceWidth || src_h != item->sourceHeight ||
        item->sourceX + src_w > 128 || item->sourceY + src_h > 128 ||
        item->texturePageId != 0 || color != 0xFFFFFF || alpha != 1.0f ||
        scale_x != 1.0f || scale_y != 1.0f) return;
    if (x == 192 && y == 64 && src_w == 16 && src_h == 16) saw_floor_tile = true;
    tile_count++;
}

static bool expect_frame(Runner* runner, float x, float y) {
    draw_count = tile_count = 0;
    saw_floor_tile = false;
    Runner_step(runner);
    Runner_beginFrame(runner, 480, 272, 480, 272, 480, 272);
    Runner_drawViews(runner, 480, 272, false);
    RunnerKeyboard_beginFrame(runner->keyboard);
    if (draw_count != 1 || last_x != x || last_y != y) {
        fprintf(stderr, "Expected one sprite at %.0f,%.0f, got %d at %.0f,%.0f\n",
                x, y, draw_count, last_x, last_y);
        return false;
    }
    if (tile_count != expected_tiles || (expected_tiles && !saw_floor_tile)) {
        fprintf(stderr, "Expected %d correctly mapped tiles, got %d\n", expected_tiles, tile_count);
        return false;
    }
    return true;
}

static bool expect_aim(void) {
    MetroAim aim = {.x = 1.0f};
    const float diagonal = 0.70710678f;
    const struct { uint8_t lx, ly; float x, y; } samples[] = {
        {255, 128, 1, 0}, {255, 255, diagonal, diagonal}, {128, 255, 0, 1},
        {1, 255, -diagonal, diagonal}, {0, 128, -1, 0},
        {0, 0, -diagonal, -diagonal}, {128, 0, 0, -1}, {248, 8, diagonal, -diagonal},
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        Metro_updateAim(&aim, samples[i].lx, samples[i].ly);
        if (!aim.active || fabsf(aim.x - samples[i].x) > 0.001f ||
            fabsf(aim.y - samples[i].y) > 0.001f) {
            fprintf(stderr, "Analog aim failed for stick sample %u,%u\n", samples[i].lx, samples[i].ly);
            return false;
        }
    }
    Metro_updateAim(&aim, 139, 117);
    if (aim.active || fabsf(aim.x - diagonal) > 0.001f || fabsf(aim.y + diagonal) > 0.001f) {
        fputs("Stick noise inside the dead zone changed the last aim direction\n", stderr);
        return false;
    }
    const unsigned movement[] = {
        PSP_CTRL_CIRCLE, PSP_CTRL_CIRCLE | PSP_CTRL_CROSS, PSP_CTRL_CROSS,
        PSP_CTRL_SQUARE | PSP_CTRL_CROSS, PSP_CTRL_SQUARE,
        PSP_CTRL_SQUARE | PSP_CTRL_TRIANGLE, PSP_CTRL_TRIANGLE, PSP_CTRL_CIRCLE | PSP_CTRL_TRIANGLE,
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        if (Metro_stickMovement(samples[i].lx, samples[i].ly) != movement[i]) {
            fputs("Stick walking chose an incorrect keyboard direction\n", stderr);
            return false;
        }
    }
    if (Metro_stickMovement(128,128) || Metro_stickMovement(139,117)) return false;
    if (!Metro_aimAt(&aim, 10, 20, 13, 24) || fabsf(aim.x-0.6f)>0.001f || fabsf(aim.y-0.8f)>0.001f)
        return false;
    MetroAim saved = aim;
    if (Metro_aimAt(&aim, 10,20,10,20) || Metro_aimAt(&aim, 0,0,INFINITY,0) ||
        aim.x != saved.x || aim.y != saved.y) return false;
    return true;
}

int main(int argc, char** argv) {
    const bool metro = argc == 3 && strcmp(argv[2], "metro") == 0;
    FILE* fixture = argc == 2 || metro ? fopen(argv[1], "rb") : NULL;
    if (!fixture) {
        fputs("Missing WAD 16 fixture\n", stderr);
        return 1;
    }
    fclose(fixture);

    DataWinParserOptions options = {
        .parseGen8 = true, .parseSprt = true, .parseBgnd = true,
        .parseObjt = true, .parseRoom = true,
        .parseTpag = true, .parseCode = true, .parseVari = true, .parseStrg = true,
        .parseTxtr = true,
    };
    DataWin* data = DataWin_parse(argv[1], options);
    if (!data || data->gen8.wadVersion != 16 || data->room.count != 1 ||
        data->sprt.count != 1 || data->txtr.count != 1 ||
        data->txtr.textures[0].blobSize == 0) {
        fputs("Expected one room and one textured sprite in WAD 16\n", stderr);
        return 1;
    }

    const char* name = metro ? "rmTrainstationDownstairs" : "rm_demo";
    const int width = metro ? 640 : 480;
    const int height = metro ? 480 : 272;
    const int start_x = metro ? 320 : 240;
    const int start_y = metro ? 224 : 136;
    expected_tiles = metro ? 745 : 0;
    const Room* room = &data->room.rooms[0];
    if (strcmp(room->name, name) || room->width != width || room->height != height ||
        room->tileCount != expected_tiles || data->bgnd.count != (metro ? 30u : 0u) ||
        (metro && strcmp(data->sprt.sprites[0].name, "sprPWalkUnarmed"))) {
        fputs("Unexpected room, sprite or tile metadata\n", stderr);
        return 1;
    }

    VMContext* vm = VM_create(data);
    Renderer* renderer = NoopRenderer_create();
    RendererVtable vtable = *renderer->vtable;
    vtable.drawSprite = record_sprite;
    vtable.drawSpritePart = record_tile;
    vtable.drawTile = NULL;
    renderer->vtable = &vtable;
    FileSystem* fs = NoopFileSystem_create();
    AudioSystem* audio = (AudioSystem*)NoopAudioSystem_create();
    Runner* runner = Runner_create(data, vm, renderer, fs, audio, 0);
    feclearexcept(FE_ALL_EXCEPT);
    Runner_initFirstRoom(runner);

    bool ok = fetestexcept(FE_DIVBYZERO | FE_INVALID) == 0;
    for (int i = 0; i < MAX_DEFAULT_ROOM_CAMERAS; i++) {
        const GMLCamera* camera = &runner->defaultCameras[i];
        for (int j = 0; j < 16; j++) {
            ok = isfinite(camera->projectionMatrix.m[j]) && ok;
        }
    }
    if (!ok) fputs("Room with omitted views must initialize finite camera matrices without FPU exceptions\n", stderr);
    ok = expect_frame(runner, start_x, start_y) && ok;
    const GMLCamera* camera = &runner->defaultCameras[0];
    if (camera->viewWidth != width || camera->viewHeight != height ||
        camera->projectionMatrix.m[0] != 2.0f / width ||
        camera->projectionMatrix.m[5] != -2.0f / height) {
        fputs("Drawing a room without views must restore the full-room projection\n", stderr);
        ok = false;
    }
    ok = expect_aim() && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_RIGHT, 0);
    ok = expect_frame(runner, start_x, start_y) && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_CIRCLE, PSP_CTRL_RIGHT);
    ok = expect_frame(runner, start_x + 2, start_y) && ok;
    ok = expect_frame(runner, start_x + 4, start_y) && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_TRIANGLE, PSP_CTRL_CIRCLE);
    ok = expect_frame(runner, start_x + 4, start_y - 2) && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_SQUARE, PSP_CTRL_TRIANGLE);
    ok = expect_frame(runner, start_x + 2, start_y - 2) && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_CROSS, PSP_CTRL_SQUARE);
    ok = expect_frame(runner, start_x + 2, start_y) && ok;
    Metro_updateMovement(runner->keyboard, 0, PSP_CTRL_CROSS);
    ok = expect_frame(runner, start_x + 2, start_y) && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_CIRCLE, 0);
    for (int i = 0; i < 256; i++) Runner_step(runner);
    ok = expect_frame(runner, width - 16, start_y) && ok;
    Metro_updateMovement(runner->keyboard, PSP_CTRL_TRIANGLE, PSP_CTRL_CIRCLE);
    for (int i = 0; i < 256; i++) Runner_step(runner);
    ok = expect_frame(runner, width - 16, 16) && ok;
    Runner_free(runner);
    renderer->vtable->destroy(renderer);
    audio->vtable->destroy(audio);
    NoopFileSystem_destroy(fs);
    VM_free(vm);
    DataWin_free(data);
    return ok ? 0 : 1;
}
