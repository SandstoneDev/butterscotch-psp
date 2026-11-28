#include "metro_audio.h"
#include "metro_body_cache.h"
#include "metro_controls.h"
#include "metro_ge.h"
#include "metro_hud.h"
#include "metro_profile.h"
#include "noop_audio_system.h"
#include "noop_file_system.h"
#include "runner.h"
#include "vm.h"

#include <malloc.h>
#include <math.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <psppower.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#define DEMO_TITLE "Butterscotch Metro B23"

PSP_MODULE_INFO("Butterscotch Metro", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);
PSP_HEAP_SIZE_KB(24576);

enum {
    SCREEN_WIDTH = 480,
    SCREEN_HEIGHT = 272,
    FRAME_STRIDE = 512,
    FRAME_BYTES = FRAME_STRIDE * SCREEN_HEIGHT * 2,
    TEXTURE_CACHE_BYTES = 8 * 1024 * 1024,
    PROFILE_MAX_SAMPLES = 120,
    PROFILE_WINDOW_US = 2000000,
};

enum { GAME_HZ = 60, MAX_SKIPPED_DRAWS = 11 };
extern FILE* demo_log_file;

static uint64_t tick_offset(unsigned tick) {
    return (uint64_t)tick * 1000000u / GAME_HZ;
}

static void trace_pace(unsigned tick, unsigned frame, unsigned start_tick,
                       unsigned start_frame, uint64_t elapsed, uint32_t max_lag) {
    if (!demo_log_file || !elapsed || tick == start_tick) return;
    unsigned ticks = tick - start_tick;
    unsigned frames = frame - start_frame;
    fprintf(demo_log_file, "event=pace mode=realtime tick=%u frame=%u ticks=%u presented=%u skipped=%u "
            "elapsed_us=%llu logic_hz=%.2f present_fps=%.2f max_lag_us=%u\n",
            tick, frame, ticks, frames, ticks - frames,
            (unsigned long long)elapsed, ticks * 1000000.0 / elapsed,
            frames * 1000000.0 / elapsed, max_lag);
}

typedef struct {
    uint32_t color;
    int16_t x, y, z;
    uint16_t padding;
} ColorVertex;

typedef struct {
    int x, y;
} ScreenPoint;

typedef struct {
    uint64_t frame_sum, step_sum, submit_sum, ge_wait_sum, vblank_sum;
    uint64_t log_sync_sum;
    unsigned log_syncs, missed_vblanks, frames_over_two_vblanks;
    unsigned frame_times[PROFILE_MAX_SAMPLES];
    unsigned frame_max, step_max, samples;
    unsigned dropped_draws, draw_calls, sprite_draws, sprite_words, arena_draws, ellipses;
    uint64_t texture_read_us, texture_decode_us, texture_admit_us, texture_upload_us, texture_read_bytes;
    unsigned texture_reads, texture_misses, texture_denials, texture_repeat_denials, texture_errors;
    unsigned texture_t8_loads, texture_png_loads;
} FrameProfile;

static uint32_t display_list[65536] __attribute__((aligned(64)));
static float sprite_x, sprite_y;
static bool boot_screen;
static const char* log_device = "ms0:";
static size_t peak_sampled_heap;
static volatile bool exit_requested;
static FILE* card_log;
static char captured_log[1024 * 1024];
static size_t captured_bytes, saved_bytes, dropped_log_bytes;
static unsigned card_log_writes, card_log_us;
static bool capture_gameplay;

static int capture_log_write(void* cookie, const char* bytes, int length) {
    (void)cookie;
    if (length <= 0) return 0;
    size_t remaining = sizeof(captured_log) - captured_bytes;
    size_t copy = (size_t)length < remaining ? (size_t)length : remaining;
    memcpy(captured_log + captured_bytes, bytes, copy);
    captured_bytes += copy;
    dropped_log_bytes += (size_t)length - copy;
    return length;
}

static int exit_callback(int arg1, int arg2, void* data) {
    (void)arg1; (void)arg2; (void)data;
    exit_requested = true;
    return 0;
}

static int callback_thread(SceSize args, void* data) {
    (void)args; (void)data;
    int callback = sceKernelCreateCallback("exit", exit_callback, NULL);
    if (callback >= 0) {
        sceKernelRegisterExitCallback(callback);
        sceKernelSleepThreadCB();
    }
    return 0;
}

static bool sibling_path(char* path, size_t size, const char* executable, const char* name) {
    const char* separator = strrchr(executable, '/');
    size_t prefix = separator ? (size_t)(separator - executable) + 1 : 0;
    int length = snprintf(path, size, "%.*s%s", (int)prefix, executable, name);
    return length >= 0 && (size_t)length < size;
}

static void sync_log(void) {
    if (!demo_log_file || fflush(demo_log_file) || capture_gameplay || !card_log) return;
    if (saved_bytes == captured_bytes) return;
    unsigned start = sceKernelGetSystemTimeLow();
    clearerr(card_log);
    saved_bytes += fwrite(captured_log + saved_bytes, 1, captured_bytes - saved_bytes, card_log);
    if (fflush(card_log) == 0) sceIoSync(log_device, 0);
    card_log_writes++;
    card_log_us += sceKernelGetSystemTimeLow() - start;
}

static void trace_phase(const char* phase) {
    if (boot_screen) {
        pspDebugScreenSetXY(0, 3);
        pspDebugScreenPrintf("phase=%-40s", phase);
    }
    if (demo_log_file) {
        fprintf(demo_log_file, "phase=%s\n", phase);
        sync_log();
    }
}

static void trace_memory(const char* phase, unsigned frame_number) {
    if (!demo_log_file) return;
    const struct mallinfo heap = mallinfo();
    if (heap.uordblks > peak_sampled_heap) peak_sampled_heap = heap.uordblks;
    fprintf(demo_log_file,
            "event=memory phase=%s frame=%u heap_used_b=%zu heap_arena_b=%zu"
            " heap_peak_sample_b=%zu user_free_b=%u user_largest_free_b=%u\n",
            phase, frame_number, heap.uordblks, heap.arena, peak_sampled_heap,
            sceKernelTotalFreeMemSize(), sceKernelMaxFreeMemSize());
}

static void record_frame(FrameProfile* profile, unsigned frame_us, unsigned step_us,
                         unsigned submit_us, unsigned ge_wait_us, unsigned vblank_us,
                         unsigned vblanks, const MetroGeStats* stats) {
    profile->frame_times[profile->samples++] = frame_us;
    profile->frame_sum += frame_us;
    profile->step_sum += step_us;
    profile->submit_sum += submit_us;
    profile->ge_wait_sum += ge_wait_us;
    profile->vblank_sum += vblank_us;
    if (vblanks > 1) profile->missed_vblanks += vblanks - 1;
    if (vblanks > 2) profile->frames_over_two_vblanks++;
    profile->dropped_draws += stats->dropped;
    profile->draw_calls += stats->draws;
    profile->ellipses += stats->ellipses;
    profile->sprite_draws += stats->sprite_draws;
    profile->sprite_words += stats->sprite_words;
    profile->arena_draws += stats->arena_draws;
    profile->texture_read_us += stats->texture.read_us;
    profile->texture_decode_us += stats->texture.decode_us;
    profile->texture_admit_us += stats->texture.admit_us;
    profile->texture_upload_us += stats->texture.upload_us;
    profile->texture_read_bytes += stats->texture.read_bytes;
    profile->texture_reads += stats->texture.reads;
    profile->texture_t8_loads += stats->texture.t8_loads;
    profile->texture_png_loads += stats->texture.png_loads;
    profile->texture_misses += stats->texture.misses;
    profile->texture_denials += stats->texture.budget_denied;
    profile->texture_repeat_denials += stats->texture.repeat_denied;
    profile->texture_errors += stats->texture.bad_header + stats->texture.io_errors +
                               stats->texture.alloc_errors + stats->texture.decode_errors;
    if (frame_us > profile->frame_max) profile->frame_max = frame_us;
    if (step_us > profile->step_max) profile->step_max = step_us;
}

static int compare_frame_times(const void* left, const void* right) {
    unsigned a = *(const unsigned*)left;
    unsigned b = *(const unsigned*)right;
    return (a > b) - (a < b);
}

static unsigned percentile(const FrameProfile* profile, unsigned pct) {
    unsigned rank = (profile->samples * pct + 99) / 100;
    return profile->frame_times[rank - 1];
}

static void trace_frame_profile(FrameProfile* profile, unsigned frame_number) {
    if (!demo_log_file || !profile->samples) return;
    unsigned count = profile->samples;
    qsort(profile->frame_times, count, sizeof(profile->frame_times[0]), compare_frame_times);
    fprintf(demo_log_file,
            "event=perf frame=%u samples=%u frame_avg_us=%u frame_max_us=%u"
            " step_avg_us=%u step_max_us=%u p50_us=%u p90_us=%u p99_us=%u\n",
            frame_number, count, (unsigned)(profile->frame_sum / count),
            profile->frame_max, (unsigned)(profile->step_sum / count), profile->step_max,
            percentile(profile, 50), percentile(profile, 90), percentile(profile, 99));
    fprintf(demo_log_file,
            "event=perf_render frame=%u submit_avg_us=%u ge_wait_avg_us=%u vblank_wait_avg_us=%u"
            " missed_vblanks=%u draw_calls=%u dropped_draws=%u log_syncs=%u log_sync_total_us=%u"
            " frames_over_two_vblanks=%u\n",
            frame_number, (unsigned)(profile->submit_sum / count),
            (unsigned)(profile->ge_wait_sum / count), (unsigned)(profile->vblank_sum / count),
            profile->missed_vblanks, profile->draw_calls, profile->dropped_draws,
            profile->log_syncs, (unsigned)profile->log_sync_sum, profile->frames_over_two_vblanks);
    fprintf(demo_log_file, "event=ge_batches frame=%u sprite_draws=%u sprite_words=%u arena_draws=%u ellipses=%u\n",
            frame_number, profile->sprite_draws, profile->sprite_words, profile->arena_draws, profile->ellipses);
    fprintf(demo_log_file, "event=prof_texture frame=%u reads=%u read_bytes=%u misses=%u"
                           " budget_denied=%u repeat_denied=%u errors=%u t8_loads=%u png_loads=%u\n",
            frame_number, profile->texture_reads, (unsigned)profile->texture_read_bytes,
            profile->texture_misses, profile->texture_denials,
            profile->texture_repeat_denials, profile->texture_errors,
            profile->texture_t8_loads, profile->texture_png_loads);
    fprintf(demo_log_file, "event=prof_texture_time frame=%u read_avg_us=%u decode_avg_us=%u"
                           " admit_avg_us=%u upload_avg_us=%u\n",
            frame_number, (unsigned)(profile->texture_read_us / count),
            (unsigned)(profile->texture_decode_us / count),
            (unsigned)(profile->texture_admit_us / count),
            (unsigned)(profile->texture_upload_us / count));
    MetroBodyCache_publish(demo_log_file, frame_number);
    MetroProf_publish(demo_log_file, frame_number, count);
    *profile = (FrameProfile){0};
}

static void trace_chunk(const char* name, int index, int total, DataWin* data, void* user) {
    (void)data; (void)user;
    char phase[64];
    snprintf(phase, sizeof(phase), "wad_chunk_%02d_of_%02d_%.4s", index + 1, total, name);
    trace_phase(phase);
}

static int show_error(const char* message) {
    if (demo_log_file) {
        fprintf(demo_log_file, "error=%s\n", message);
        sync_log();
        fclose(demo_log_file);
        demo_log_file = NULL;
    }
    if (card_log) { fclose(card_log); card_log = NULL; }
    pspDebugScreenInit();
    pspDebugScreenPrintf(DEMO_TITLE "\n\n%s\n\nPress START to exit.\n", message);
    SceCtrlData pad = {0};
    do {
        sceCtrlReadBufferPositive(&pad, 1);
        sceDisplayWaitVblankStart();
    } while (!(pad.Buttons & PSP_CTRL_START) && !exit_requested);
    sceKernelExitGame();
    return 1;
}

static void init_gu(void) {
    sceGuInit();
    sceGuStart(GU_DIRECT, display_list);
    sceGuDrawBuffer(GU_PSM_5650, NULL, FRAME_STRIDE);
    sceGuDispBuffer(SCREEN_WIDTH, SCREEN_HEIGHT, (void*)(uintptr_t)FRAME_BYTES, FRAME_STRIDE);
    sceGuOffset(2048 - SCREEN_WIDTH / 2, 2048 - SCREEN_HEIGHT / 2);
    sceGuViewport(2048, 2048, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceGuScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuShadeModel(GU_SMOOTH);
    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

static float visual_random(uint32_t* state) {
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) * (1.0f / 16777216.0f);
}

static ScreenPoint draw_reticle(const MetroAim* aim, const Instance* target) {
    enum { RADIUS = 22, MARGIN = 8 };
    float x, y;
    metro_ge_project(target ? target->x : sprite_x + aim->x * RADIUS,
                     target ? target->y : sprite_y + aim->y * RADIUS, &x, &y);
    ScreenPoint center = {
        (int)(fminf(fmaxf(x, MARGIN), SCREEN_WIDTH - MARGIN) + 0.5f),
        (int)(fminf(fmaxf(y, MARGIN), SCREEN_HEIGHT - MARGIN) + 0.5f),
    };
    const int cx = center.x, cy = center.y;
    const uint32_t outline = 0xFF000000u, yellow = target ? 0xFF4040FFu : 0xFF00FFFFu;
    ColorVertex* vertices = sceGuGetMemory(8 * sizeof(*vertices));
    vertices[0] = (ColorVertex){outline, cx - 7, cy - 1, 0, 0};
    vertices[1] = (ColorVertex){outline, cx + 8, cy + 2, 0, 0};
    vertices[2] = (ColorVertex){outline, cx - 1, cy - 7, 0, 0};
    vertices[3] = (ColorVertex){outline, cx + 2, cy + 8, 0, 0};
    vertices[4] = (ColorVertex){yellow, cx - 6, cy, 0, 0};
    vertices[5] = (ColorVertex){yellow, cx + 7, cy + 1, 0, 0};
    vertices[6] = (ColorVertex){yellow, cx, cy - 6, 0, 0};
    vertices[7] = (ColorVertex){yellow, cx + 1, cy + 7, 0, 0};
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                   8, NULL, vertices);
    sceGuEnable(GU_TEXTURE_2D);
    return center;
}

static int find_object(const DataWin* data, const char* name) {
    for (uint32_t i = 0; i < data->objt.count; i++) {
        const char* candidate = data->objt.objects[i].name;
        if (candidate && strcmp(candidate, name) == 0) return (int)i;
    }
    return -1;
}

static Instance* find_active_instance(const Runner* runner, int object) {
    if (object < 0) return NULL;
    Instance** instances = runner->instancesByExactObject[object];
    for (ptrdiff_t i = 0; i < arrlen(instances); i++) {
        Instance* instance = instances[i];
        if (instance->active && !instance->destroyed) {
            return instance;
        }
    }
    return NULL;
}

static unsigned count_enemies(const Runner* runner, int enemy_parent, int special_enemy) {
    unsigned count = 0;
    const DataWin* data = runner->dataWin;
    for (ptrdiff_t i = 0; i < arrlen(runner->instances); i++) {
        const Instance* instance = runner->instances[i];
        if (!instance->active || instance->destroyed) continue;
        for (int object = instance->objectIndex; object >= 0 && (uint32_t)object < data->objt.count;
             object = data->objt.objects[object].parentId) {
            if (object == enemy_parent || object == special_enemy) {
                count++;
                break;
            }
        }
    }
    return count;
}

static bool is_target(const Runner* runner, const Instance* instance, int parent, int special) {
    if (!instance || !instance->active || instance->destroyed) return false;
    for (int object = instance->objectIndex; object >= 0 && (uint32_t)object < runner->dataWin->objt.count;
         object = runner->dataWin->objt.objects[object].parentId)
        if (object == parent || object == special) return true;
    return false;
}

static Instance* lock_instance(Runner* runner, int id, int parent, int special) {
    if (id < 0) return NULL;
    ptrdiff_t slot = hmgeti(runner->instancesById, id);
    Instance* instance = slot >= 0 ? runner->instancesById[slot].value : NULL;
    return is_target(runner, instance, parent, special) ? instance : NULL;
}

static Instance* acquire_target(const Runner* runner, const Instance* player, const MetroAim* aim,
                                int parent, int special) {
    Instance* best = NULL;
    float best_score = INFINITY;
    float cursor_x = player->x + aim->x * 64, cursor_y = player->y + aim->y * 64;
    for (ptrdiff_t i = 0; i < arrlen(runner->instances); i++) {
        Instance* candidate = runner->instances[i];
        if (!is_target(runner, candidate, parent, special)) continue;
        float sx, sy;
        metro_ge_project(candidate->x, candidate->y, &sx, &sy);
        if (!isfinite(sx) || !isfinite(sy) || sx < 0 || sy < 0 || sx >= SCREEN_WIDTH || sy >= SCREEN_HEIGHT) continue;
        float dx = candidate->x - cursor_x, dy = candidate->y - cursor_y;
        float score = dx * dx + dy * dy;
        if (score < best_score) { best = candidate; best_score = score; }
    }
    return best;
}

static void update_game_buttons(Runner* runner, unsigned buttons, unsigned previous) {
    unsigned changed = buttons ^ previous;
    if (changed & PSP_CTRL_RTRIGGER) {
        if (buttons & PSP_CTRL_RTRIGGER) RunnerMouse_onButtonDown(runner->mouse, GML_MB_LEFT);
        else RunnerMouse_onButtonUp(runner->mouse, GML_MB_LEFT);
    }
    if (changed & PSP_CTRL_SQUARE) {
        if (buttons & PSP_CTRL_SQUARE) RunnerMouse_onButtonDown(runner->mouse, GML_MB_RIGHT);
        else RunnerMouse_onButtonUp(runner->mouse, GML_MB_RIGHT);
    }
    if (!!(buttons & (PSP_CTRL_UP | PSP_CTRL_CROSS)) != !!(previous & (PSP_CTRL_UP | PSP_CTRL_CROSS))) {
        if (buttons & (PSP_CTRL_UP | PSP_CTRL_CROSS)) RunnerKeyboard_onKeyDown(runner->keyboard, 32);
        else RunnerKeyboard_onKeyUp(runner->keyboard, 32);
    }
    if (changed & PSP_CTRL_SELECT) {
        if (buttons & PSP_CTRL_SELECT) RunnerKeyboard_onKeyDown(runner->keyboard, 'R');
        else RunnerKeyboard_onKeyUp(runner->keyboard, 'R');
    }
}

int main(int argc, char** argv) {
    int thread = sceKernelCreateThread("exit_callback", callback_thread, 0x11, 0x1000, 0, NULL);
    if (thread >= 0) sceKernelStartThread(thread, 0, NULL);
    sceCtrlSetSamplingCycle(0);
    int sampling_mode = sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    char path[1024];
    const char* executable = argc > 0 && argv[0] ? argv[0] : "";
    FILE* profile_flag = sibling_path(path, sizeof(path), executable, "profile.flag") ? fopen(path, "rb") : NULL;
    bool detailed_profile = profile_flag != NULL;
    if (profile_flag) fclose(profile_flag);
    FILE* cache_off = sibling_path(path, sizeof(path), executable, "body_cache_off.flag") ? fopen(path, "rb") : NULL;
    bool cache_enabled = cache_off == NULL;
    if (cache_off) fclose(cache_off);
    FILE* cache_check = sibling_path(path, sizeof(path), executable, "body_cache_check.flag") ? fopen(path, "rb") : NULL;
    bool verify_cache = cache_check != NULL;
    if (cache_check) fclose(cache_check);
    pspDebugScreenInit();
    pspDebugScreenPrintf(DEMO_TITLE "\n\nFree play\n");

    if (!strncmp(executable, "ef0:", 4)) log_device = "ef0:";
    if (sibling_path(path, sizeof(path), executable, "play.log")) {
        card_log = fopen(path, "wb");
        if (card_log) demo_log_file = funopen(NULL, NULL, capture_log_write, NULL, NULL);
        if (card_log && !demo_log_file) { fclose(card_log); card_log = NULL; }
        if (demo_log_file) {
            static char log_buffer[8192];
            setvbuf(demo_log_file, log_buffer, _IOFBF, sizeof(log_buffer));
            fprintf(demo_log_file, "build=23 upstream=0c94bfb sdk=%s\n", __VERSION__);
            fputs("event=controls mode=stick_walk_heading_lock L=hold_lock R=attack square=pickup_throw cross=finish\n", demo_log_file);
            fprintf(demo_log_file, "event=log_capture mode=ram capacity_b=%zu\n", sizeof(captured_log));
            fprintf(demo_log_file, "event=profiling mode=%s\n", detailed_profile ? "detailed" : "step_sampled");
            fprintf(demo_log_file, "event=step_profile period=4 phase_rotate_ticks=64 peaks=every_tick "
                    "restart=every_request mask_timers=pair,line ai_events=step,alarm values=inclusive\n");
            fprintf(demo_log_file, "event=run mode=realtime seed=0 target_hz=%u split_period=%u\n",
                    GAME_HZ, METRO_DRAW_SAMPLE_PERIOD);
            fprintf(demo_log_file, "event=clock cpu_mhz=%d bus_mhz=%d\n",
                    scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt());
            fprintf(demo_log_file, "controller=analog set_mode_result=%d\n", sampling_mode);
        }
    }
    trace_phase("debug_screen_begin");
    boot_screen = true;
    trace_phase("fixture_open_begin");
    if (!sibling_path(path, sizeof(path), executable, "metro.win"))
        return show_error("Fixture path is too long.");
    FILE* file = fopen(path, "rb");
    if (!file) return show_error("Place metro.win beside EBOOT.PBP.");
    trace_phase("fixture_open_ok");
    fclose(file);

    DataWinParserOptions options = {
        .parseGen8 = true, .parseSprt = true, .parseBgnd = true,
        .parseObjt = true, .parseRoom = true, .parseScpt = true, .parseGlob = true,
        .parsePath = true, .parseFunc = true, .parseSond = true, .parseFont = true, .parseOptn = true,
        .parseTpag = true, .parseCode = true, .parseVari = true, .parseStrg = true,
        .parseTxtr = true, .lazyLoadTextures = true,
        .progressCallback = trace_chunk,
    };
    trace_memory("before_wad", 0);
    trace_phase("wad_parse_begin");
    DataWin* data = DataWin_parse(path, options);
    trace_memory("after_wad", 0);
    trace_phase("wad_parse_ok");
    if (!data || data->gen8.wadVersion != 16 || data->scpt.count == 0 || data->txtr.count == 0)
        return show_error("Invalid Metro WAD 16 room.");
    if (demo_log_file) {
        size_t mask_bytes = 0;
        unsigned masked_sprites = 0, mask_frames = 0;
        for (unsigned i = 0; i < data->sprt.count; i++) {
            const Sprite* sprite = &data->sprt.sprites[i];
            if (!sprite->present || !sprite->maskCount) continue;
            masked_sprites++;
            mask_frames += sprite->maskCount;
            mask_bytes += (size_t)((sprite->maskWidth + 7) / 8) * sprite->maskHeight * sprite->maskCount;
        }
        fprintf(demo_log_file, "event=masks_boot sprites=%u frames=%u packed_b=%zu\n",
                masked_sprites, mask_frames, mask_bytes);
    }
    const int player_object = find_object(data, "objPlayerMouse");
    const int dead_object = find_object(data, "objPlayerDead");
    const int effector_object = find_object(data, "objEffector");
    const int enemy_parent = find_object(data, "objEnemy");
    const int special_enemy = find_object(data, "objESubwayStatic");
    if (player_object < 0) return show_error("Metro player object is missing.");
    MetroBodyCache_init(find_object(data, "objDeadBody"), dead_object, cache_enabled, verify_cache);
    MetroBodyCache_logConfig(demo_log_file);

    trace_phase("vm_create_begin");
    VMContext* vm = VM_create(data);
    trace_phase("vm_create_ok");
    Renderer* renderer = metro_ge_create_renderer(TEXTURE_CACHE_BYTES, false);
    if (demo_log_file) fputs("event=ge_mode mode=b22 primitives=triangles,lines,ellipses\n", demo_log_file);
    if (!renderer) return show_error("Could not initialize the Metro renderer.");
    uint32_t atlas_open_start = sceKernelGetSystemTimeLow();
    bool native_atlas = sibling_path(path, sizeof(path), executable, "metro.t8") && metro_ge_open_t8(path, data);
    if (demo_log_file) fprintf(demo_log_file, "event=t8_bank ready=%d header_us=%u\n",
                               native_atlas, sceKernelGetSystemTimeLow() - atlas_open_start);
    FileSystem* fs = NoopFileSystem_create();
    trace_phase("audio_init_begin");
    AudioSystem* audio = sibling_path(path, sizeof(path), executable, "metro.audio")
                         ? metro_audio_create(path) : NULL;
    if (!audio) audio = (AudioSystem*)NoopAudioSystem_create();
    trace_phase("audio_init_end");
    trace_phase("runner_create_begin");
    Runner* runner = Runner_create(data, vm, renderer, fs, audio, 0);
    Runner_setMetroDrawFastPath(runner, true);
    if (demo_log_file) {
        fprintf(demo_log_file, "event=draw_fast mode=native solid_code=%d wall_code=%d melee_code=%d stationary_code=%d\n",
                (int)runner->metroDrawFastSolidCode, (int)runner->metroDrawFastWallCode,
                (int)runner->metroDrawFastEnemyCode[0], (int)runner->metroDrawFastEnemyCode[1]);
    }
    trace_phase("room_init_begin");
    Runner_initFirstRoom(runner);
    const Room* room = runner->currentRoom;
    if (!room || !room->name || strcmp(room->name, "rmTrainstationDownstairs"))
        return show_error("Metro downstairs must be the first room.");
    runner->metroPlacementGridEnabled = true;
    if (demo_log_file) {
        fprintf(demo_log_file, "event=collision_line_scripts simple=%d double=%d ext=%d\n",
                (int)vm->metroLineCode[0], (int)vm->metroLineCode[1], (int)vm->metroLineCode[2]);
    }
    if (demo_log_file) {
        fprintf(demo_log_file, "room=%s width=%u height=%u tiles=%u pages=%u\n",
                room->name, room->width, room->height, room->tileCount, data->txtr.count);
    }
    trace_memory("after_room", 0);
    trace_phase("room_init_ok");
    const int complete_var = VM_getOrAllocateVarID(vm, "metro_complete");
    const int shake_var = VM_getOrAllocateVarID(vm, "shake");
    const int score_var = VM_getOrAllocateVarID(vm, "myscore");
    const int ammo_var = VM_getOrAllocateVarID(vm, "ammo");
    const int action_var = VM_getOrAllocateVarID(vm, "action");
    bool hud_ready = sibling_path(path, sizeof(path), executable, "metro-ui.dat") && metro_hud_load(path);
    if (demo_log_file) fprintf(demo_log_file, "event=hud_init loaded=%d\n", hud_ready);
    trace_phase("gu_init_begin");
    boot_screen = false;
    init_gu();
    if (demo_log_file) {
        fprintf(demo_log_file, "event=video_memory framebuffers_b=%u vram_total_b=%u\n",
                2u * FRAME_BYTES, sceGeEdramGetSize());
    }
    trace_phase("gu_init_ok");
    metro_audio_start_music(audio);

    unsigned previous = 0;
    unsigned frame_number = 0;
    unsigned tick_number = 0, skipped_since_present = 0;
    unsigned pace_tick = 0, pace_frame = 0, step_work_us = 0;
    uint32_t max_lag = 0;
    unsigned room_frame = 0;
    uintptr_t framebuffer_offset = 0;
    uint32_t visual_state = 1;
    bool log_pending = false;
    MetroAim aim = {.x = 1.0f};
    MetroAim logged_aim = aim;
    unsigned previous_movement = 0;
    int locked_id = -1, logged_lock = -1;
    Instance* locked = NULL;
    SceCtrlData pad = {.Lx = 128, .Ly = 128};
    SceCtrlLatch latch = {0};
    sceCtrlReadLatch(&latch);
    bool player_alive = false;
    bool level_complete = false;
    bool was_shaking = false;
    MetroHudStats logged_hud = {0};
    FrameProfile profile = {0};
    const bool profile_enabled = demo_log_file != NULL;
    MetroProf_init(profile_enabled, data);
    MetroProf_setDetailed(detailed_profile);
    if (demo_log_file) {
        volatile uint32_t timer_probe = 0;
        uint64_t probe_start = sceKernelGetSystemTimeWide();
        for (unsigned i = 0; i < 256; i++) timer_probe = sceKernelGetSystemTimeLow();
        uint64_t probe_us = sceKernelGetSystemTimeWide() - probe_start;
        fprintf(demo_log_file, "event=profile_timer_probe calls=256 wall_us=%llu enemy_base=%d\n",
                (unsigned long long)probe_us, (int)MetroProf_enemyBase());
        (void)timer_probe;
    }
    if (demo_log_file) fputs("event=gameplay_begin log=ram\n", demo_log_file);
    sync_log();
    capture_gameplay = true;
    uint64_t pace_start = sceKernelGetSystemTimeWide();
    uint64_t game_epoch = pace_start;
    uint64_t previous_present = pace_start;
    unsigned previous_vcount = profile_enabled ? sceDisplayGetVcount() : 0;
    while (!runner->shouldExit && !exit_requested) {
        uint64_t due = game_epoch + tick_offset(tick_number);
        uint64_t now = sceKernelGetSystemTimeWide();
        if (now < due) {
            sceKernelDelayThread((SceUInt)(due - now));
            now = sceKernelGetSystemTimeWide();
        }
        uint64_t lag = now > due ? now - due : 0;
        if (lag > max_lag) max_lag = lag > UINT32_MAX ? UINT32_MAX : (uint32_t)lag;
        SceCtrlData sample;
        if (sceCtrlPeekBufferPositive(&sample, 1) > 0) pad = sample;
        unsigned pressed = sceCtrlReadLatch(&latch) > 0 ? latch.uiMake : 0;
        if ((pad.Buttons | pressed) & PSP_CTRL_START) {
            if (demo_log_file) {
                fprintf(demo_log_file, "event=start frame=%u buttons=%x pressed=%x x=%.0f y=%.0f\n",
                        frame_number, pad.Buttons, pressed, sprite_x, sprite_y);
            }
            trace_phase("start_pressed");
            break;
        }
        // Preserve a short attack or restart tap between controller polls.
        unsigned actions = PSP_CTRL_SELECT | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SQUARE | PSP_CTRL_CROSS;
        unsigned buttons = pad.Buttons |
                           ((pad.Buttons | pressed) & actions);
        uint8_t lx = pad.Lx, ly = pad.Ly;
        unsigned movement = Metro_stickMovement(lx, ly);
        bool movement_changed = movement != previous_movement;
        Metro_updateGameMovement(runner->keyboard, movement, previous_movement);
        previous_movement = movement;
        update_game_buttons(runner, buttons, previous);
        Metro_updateAim(&aim, lx, ly);
        Instance* player = find_active_instance(runner, player_object);
        locked = player ? lock_instance(runner, locked_id, enemy_parent, special_enemy) : NULL;
        if (!(buttons & PSP_CTRL_LTRIGGER) || !player) locked = NULL;
        if (player && (buttons & PSP_CTRL_LTRIGGER) && !(previous & PSP_CTRL_LTRIGGER))
            locked = acquire_target(runner, player, &aim, enemy_parent, special_enemy);
        locked_id = locked ? locked->instanceId : -1;
        if (player && locked) Metro_aimAt(&aim, player->x, player->y, locked->x, locked->y);
        if (player) {
            runner->mouse->worldPositionOverride = true;
            runner->mouse->worldX = locked ? locked->x : player->x + aim.x * 64.0f;
            runner->mouse->worldY = locked ? locked->y : player->y + aim.y * 64.0f;
        }
        runner->deltaTime = 1000000.0 / GAME_HZ;
        MetroProf_startStep(tick_number + 1, frame_number, room_frame, buttons, player != NULL);
        uint64_t step_start = profile_enabled ? sceKernelGetSystemTimeWide() : 0;
        MetroProf_begin(METRO_PROF_STEP);
        Runner_step(runner);
        if (runner->pendingRoom >= 0) room_frame = 0;
        bool profile_restart = profile_enabled && runner->pendingRoom != -1;
        if (profile_restart) MetroProf_begin(METRO_PROF_RESTART);
        if (runner->pendingRoom != -1) MetroBodyCache_clear();
        Runner_handlePendingRoomChange(runner);
        if (profile_restart) locked_id = -1;
        if (profile_restart) MetroProf_end();
        MetroProf_end();
        uint64_t step_end = profile_enabled ? sceKernelGetSystemTimeWide() : 0;
        step_work_us += (unsigned)(step_end - step_start);
        MetroProf_sampleCollision(tick_number + 1);
        bool flush_this_frame = frame_number == 0;
        player = find_active_instance(runner, player_object);
        // Re-resolve by ID after gameplay may destroy or replace the target.
        locked = player ? lock_instance(runner, locked_id, enemy_parent, special_enemy) : NULL;
        locked_id = locked ? locked->instanceId : -1;
        if (demo_log_file && locked_id != logged_lock) {
            fprintf(demo_log_file, "event=lock tick=%u target=%d held=%d\n", tick_number + 1, locked_id, !!(buttons & PSP_CTRL_LTRIGGER));
            logged_lock = locked_id;
        }
        MetroProf_finishStep(player != NULL);
        if (player) {
            sprite_x = player->x;
            sprite_y = player->y;
        }
        if (demo_log_file && (movement_changed || buttons != previous || ((buttons || movement) && tick_number % GAME_HZ == 0))) {
            fprintf(demo_log_file, "event=move frame=%u buttons=%x movement=%x stick=%u,%u x=%.0f y=%.0f tick=%u\n",
                    frame_number, buttons, movement, (unsigned)lx, (unsigned)ly, sprite_x, sprite_y, tick_number + 1);
            log_pending = true;
        }
        bool alive = player != NULL;
        bool spawned = alive && !player_alive;
        if (alive != player_alive) {
            player_alive = alive;
            if (demo_log_file) {
                fprintf(demo_log_file, "event=player frame=%u alive=%d x=%.0f y=%.0f tick=%u\n",
                        frame_number, player_alive, sprite_x, sprite_y, tick_number + 1);
                log_pending = true;
                flush_this_frame = true;
            }
        }
        bool complete = RValue_toBool(Instance_getSelfVar(vm->globalScopeInstance, complete_var));
        if (demo_log_file && complete && !level_complete) {
            fprintf(demo_log_file, "event=metro_complete frame=%u x=%.0f y=%.0f\n",
                    frame_number, sprite_x, sprite_y);
            log_pending = true;
            flush_this_frame = true;
        }
        level_complete = complete;
        float shake = (float)RValue_toReal(Instance_getSelfVar(vm->globalScopeInstance, shake_var));
        float shake_x = 0.0f, shake_y = 0.0f;
        if (shake > 0.0f) {
            shake = fmaxf(0.0f, shake - 0.5f);
            Instance_setSelfVar(vm->globalScopeInstance, shake_var, RValue_makeReal(shake));
            shake_x = (visual_random(&visual_state) * 0.66f - 0.33f) * shake;
            shake_y = (visual_random(&visual_state) * 0.66f - 0.33f) * shake;
        }
        bool shaking = shake > 0.0f;
        if (demo_log_file && shaking != was_shaking) {
            fprintf(demo_log_file, "event=shake frame=%u active=%d x=%.2f y=%.2f strength=%.1f\n",
                    frame_number, shaking, shake_x, shake_y, shake);
            log_pending = true;
        }
        was_shaking = shaking;
        float vignette_radius_noise = visual_random(&visual_state);
        float vignette_color_noise = visual_random(&visual_state);
        tick_number++;
        if (frame_number && !spawned && skipped_since_present < MAX_SKIPPED_DRAWS &&
            sceKernelGetSystemTimeWide() >= game_epoch + tick_offset(tick_number)) {
            skipped_since_present++;
            room_frame++;
            previous = buttons;
            RunnerKeyboard_beginFrame(runner->keyboard);
            RunnerMouse_beginFrame(runner->mouse);
            continue;
        }
        skipped_since_present = 0;
        MetroProf_sampleDraw(frame_number);
        MetroProf_begin(METRO_PROF_DRAW);
        {
            METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
            sceGuStart(GU_DIRECT, display_list);
            MetroProf_beginGe();
            metro_ge_begin_frame(sizeof(display_list));
            metro_ge_set_shake(shake_x, shake_y);
        }
        Runner_drawPre(runner, SCREEN_WIDTH, SCREEN_HEIGHT);
        Runner_beginFrame(runner, SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_WIDTH, SCREEN_HEIGHT,
                          SCREEN_WIDTH, SCREEN_HEIGHT);
        MetroProf_markGe(METRO_GE_ROOM);
        Runner_drawViews(runner, SCREEN_WIDTH, SCREEN_HEIGHT, false);
        metro_ge_postprocess(room_frame, vignette_radius_noise, vignette_color_noise);
        MetroProf_markGe(METRO_GE_GUI);
        Runner_drawPost(runner, SCREEN_WIDTH, SCREEN_HEIGHT);
        Runner_drawGUI(runner, SCREEN_WIDTH, SCREEN_HEIGHT, SCREEN_WIDTH, SCREEN_HEIGHT);
        metro_ge_end_frame();
        if (hud_ready) {
            bool dead = !player && find_active_instance(runner, dead_object) != NULL;
            Instance* effector = player ? find_active_instance(runner, effector_object) : NULL;
            int action = effector ? RValue_toInt32(Instance_getSelfVar(effector, action_var)) : 0;
            int score = RValue_toInt32(Instance_getSelfVar(vm->globalScopeInstance, score_var));
            int ammo = player ? RValue_toInt32(Instance_getSelfVar(player, ammo_var)) : 0;
            int sprite = player ? player->spriteIndex : -1;
            const char* sprite_name = sprite >= 0 && (uint32_t)sprite < data->sprt.count
                                    ? data->sprt.sprites[sprite].name : NULL;
            MetroHudStats hud;
            {
                METRO_DRAW_SCOPE(METRO_DRAW_HUD);
                hud = metro_hud_draw(frame_number, room_frame, score, sprite_name, ammo, action, dead, complete);
            }
            if (demo_log_file && (frame_number == 0 || logged_hud.score != hud.score ||
                logged_hud.ammo != hud.ammo || logged_hud.capacity != hud.capacity ||
                logged_hud.dead != hud.dead || logged_hud.complete != hud.complete)) {
                fprintf(demo_log_file, "event=hud frame=%u glyphs=%u score=%d ammo=%d capacity=%d dead=%d complete=%d\n",
                        frame_number, hud.glyphs, hud.score, hud.ammo, hud.capacity, hud.dead, hud.complete);
                log_pending = true;
            }
            logged_hud = hud;
        }
        ScreenPoint reticle = {0};
        {
            METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
            MetroProf_markGe(METRO_GE_RETICLE);
            locked = lock_instance(runner, locked_id, enemy_parent, special_enemy);
            if (player) reticle = draw_reticle(&aim, locked);
            sceGuFinish();
        }
        MetroProf_end();
        uint64_t submit_end = profile_enabled ? sceKernelGetSystemTimeWide() : 0;
        sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
        uint64_t ge_end = profile_enabled ? sceKernelGetSystemTimeWide() : 0;
        MetroProf_endGe();
        if (demo_log_file && (frame_number == 0 || room_frame == 36 || frame_number % 30 == 0)) {
            const volatile uint16_t* frame =
                (const volatile uint16_t*)(((uintptr_t)sceGeEdramGetAddr() + framebuffer_offset) | 0x40000000u);
            if (frame_number == 0) {
                fprintf(demo_log_file, "event=ge_sample background=%04x reticle=%04x\n",
                        (unsigned)frame[0], (unsigned)frame[reticle.y * FRAME_STRIDE + reticle.x]);
                const MetroGeStats startup = metro_ge_stats();
                fprintf(demo_log_file, "event=atlas_boot t8_loads=%u png_loads=%u reads=%u read_bytes=%zu "
                        "read_us=%u decode_us=%u admit_us=%u upload_us=%u resident_b=%zu t8_b=%zu\n",
                        startup.texture.t8_loads, startup.texture.png_loads, startup.texture.reads,
                        startup.texture.read_bytes, startup.texture.read_us, startup.texture.decode_us,
                        startup.texture.admit_us, startup.texture.upload_us, startup.resident_bytes,
                        startup.t8_resident_bytes);
                if (hud_ready) {
                    unsigned pixels = 0;
                    for (int y = 10; y < 30; y++) {
                        for (int x = SCREEN_WIDTH - 85; x < SCREEN_WIDTH - 10; x++) {
                            pixels += frame[y * FRAME_STRIDE + x] != 0;
                        }
                    }
                    fprintf(demo_log_file, "event=hud_pixels score_region_nonzero=%u\n", pixels);
                }
            }
            const MetroGeStats stats = metro_ge_stats();
            const GMLCamera* camera = Runner_getCameraForView(runner, 0);
            fprintf(demo_log_file, "event=visual frame=%u room_frame=%u angle=%.3f shake=%.1f"
                    " shapes=%u top=%04x bottom=%04x\n", frame_number, room_frame,
                    camera ? camera->viewAngle : 0.0, shake, stats.shapes,
                    (unsigned)frame[16 * FRAME_STRIDE + 5], (unsigned)frame[255 * FRAME_STRIDE + 5]);
            log_pending = true;
        }
        uint64_t vblank_start = frame_number == 0 && profile_enabled
                                ? sceKernelGetSystemTimeWide() : ge_end;
        sceDisplayWaitVblankStart();
        framebuffer_offset = (uintptr_t)sceGuSwapBuffers();
        uint64_t present = sceKernelGetSystemTimeWide();
        if (frame_number == 0) {
            // Texture warm-up on the first frame does not create a backlog.
            game_epoch = present - tick_offset(tick_number);
            pace_start = present;
            pace_tick = tick_number;
            pace_frame = 1;
            max_lag = 0;
        }
        if (profile_enabled) {
            unsigned vcount = sceDisplayGetVcount();
            const MetroGeStats stats = metro_ge_stats();
            record_frame(&profile, (unsigned)(present - previous_present),
                         step_work_us, (unsigned)(submit_end - step_end),
                         (unsigned)(ge_end - submit_end), (unsigned)(present - vblank_start),
                         vcount - previous_vcount, &stats);
            previous_present = present;
            previous_vcount = vcount;
            if (profile.frame_sum >= PROFILE_WINDOW_US || profile.samples == PROFILE_MAX_SAMPLES) {
                trace_frame_profile(&profile, frame_number + 1);
                trace_pace(tick_number, frame_number + 1, pace_tick, pace_frame,
                           present - pace_start, max_lag);
                pace_start = present;
                pace_tick = tick_number;
                pace_frame = frame_number + 1;
                max_lag = 0;
                trace_memory("periodic", frame_number + 1);
                fprintf(demo_log_file, "event=atlas frame=%u bytes=%zu peak_b=%zu pages=%u loads=%u dropped=%u bad_page=%d enemies=%u "
                        "t8_pages=%u t8_b=%zu\n",
                        frame_number + 1, stats.resident_bytes, stats.peak_resident_bytes,
                        stats.resident_pages, stats.page_loads, stats.dropped, stats.first_bad_page,
                        count_enemies(runner, enemy_parent, special_enemy), stats.t8_resident_pages,
                        stats.t8_resident_bytes);
                log_pending = true;
                flush_this_frame = true;
            }
        }
        step_work_us = 0;
        RunnerKeyboard_beginFrame(runner->keyboard);
        RunnerMouse_beginFrame(runner->mouse);
        if (demo_log_file) {
            if (flush_this_frame) {
                const GMLCamera* camera = Runner_getCameraForView(runner, 0);
                if (camera) {
                    fprintf(demo_log_file, "event=camera frame=%u x=%.1f y=%.1f w=%d h=%d\n",
                            frame_number, camera->viewX, camera->viewY, camera->viewWidth, camera->viewHeight);
                }
            }
            if (frame_number == 0) {
                const MetroGeStats stats = metro_ge_stats();
                fprintf(demo_log_file, "event=first_frame parts=%u sprites=%u dropped=%u x=%.0f y=%.0f buttons=%x\n",
                        stats.parts, stats.sprites, stats.dropped, sprite_x, sprite_y, buttons);
            }
            float dot = aim.x * logged_aim.x + aim.y * logged_aim.y;
            if (frame_number == 0 || aim.active != logged_aim.active || dot < 0.9962f) {
                fprintf(demo_log_file, "event=aim frame=%u stick=%u,%u active=%d dir=%.3f,%.3f reticle=%d,%d\n",
                        frame_number, (unsigned)lx, (unsigned)ly, aim.active,
                        aim.x, aim.y, reticle.x, reticle.y);
                logged_aim = aim;
                log_pending = true;
            }
            if (log_pending && flush_this_frame) {
                uint32_t sync_start = sceKernelGetSystemTimeLow();
                sync_log();
                profile.log_sync_sum += sceKernelGetSystemTimeLow() - sync_start;
                profile.log_syncs++;
                log_pending = false;
            }
        }
        frame_number++;
        room_frame++;
        previous = buttons;
    }

    trace_frame_profile(&profile, frame_number);
    if (demo_log_file && exit_requested)
        fprintf(demo_log_file, "event=home frame=%u tick=%u\n", frame_number, tick_number);
    MetroProf_publishDrawObjects(demo_log_file);
    trace_pace(tick_number, frame_number, pace_tick, pace_frame,
               sceKernelGetSystemTimeWide() - pace_start, max_lag);
    trace_memory("before_shutdown", frame_number);
    trace_phase("shutdown_begin");
    MetroProf_stop();
    sceGuTerm();
    metro_hud_free();
    Runner_free(runner);
    renderer->vtable->destroy(renderer);
    audio->vtable->destroy(audio);
    NoopFileSystem_destroy(fs);
    VM_free(vm);
    DataWin_free(data);
    if (demo_log_file) {
        // Finish the bounded RAM capture at the normal teardown boundary.
        fflush(demo_log_file);
        if (card_log) {
            capture_gameplay = false;
            sync_log();
            fprintf(card_log, "event=log_capture_end captured_b=%zu dropped_b=%zu saved_b=%zu card_writes=%u card_us=%u error=%d\n",
                    captured_bytes, dropped_log_bytes, saved_bytes, card_log_writes, card_log_us,
                    saved_bytes != captured_bytes || ferror(card_log));
            fputs("event=exit\n", card_log);
            fflush(card_log);
            sceIoSync(log_device, 0);
        }
        fclose(demo_log_file);
        demo_log_file = NULL;
        if (card_log) { fclose(card_log); card_log = NULL; }
    }
    sceKernelExitGame();
    return 0;
}
