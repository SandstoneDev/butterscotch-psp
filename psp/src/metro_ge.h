#ifndef METRO_GE_H
#define METRO_GE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const void* pixels;
    int width, height;
    const uint32_t* palette; // RGBA8888 palette for swizzled T8
} MetroGePage;

typedef struct {
    const MetroGePage* pages;
    unsigned page_count;
    int bound_page;
} MetroGeAtlas;

typedef struct {
    uint16_t u0, v0, u1, v1;
    float left, top, right, bottom;
    float pivot_x, pivot_y;
    float angle_deg;
    uint32_t color;
    float alpha;
} MetroGeQuad;

typedef struct {
    uint16_t u, v;
    uint32_t color;
    float x, y, z;
} MetroGeQuadVertex;

// Start with bound_page = -1. Reset it when another pass changes TexImage.
// Pages use aligned linear RGBA8888 or aligned swizzled T8, both with width stride.
bool metro_ge_bind_page(MetroGeAtlas* atlas, int page);

// Quad corner order matches the GE index buffer: top left, bottom right,
// top right, bottom left. GML angles are counter-clockwise.
void metro_ge_quad_vertices(const MetroGeQuad* quad, float sine, float cosine,
                            MetroGeQuadVertex vertices[4]);

typedef struct Renderer Renderer;
typedef struct DataWin DataWin;

typedef struct {
    uint32_t read_us, decode_us, admit_us, upload_us;
    size_t read_bytes;
    unsigned reads, misses, budget_denied, repeat_denied;
    unsigned bad_header, io_errors, alloc_errors, decode_errors;
    unsigned t8_loads, png_loads;
} MetroGeTextureProfile;

typedef struct {
    unsigned sprites, parts, draws, dropped, shapes;
    unsigned sprite_draws, sprite_words, arena_draws;
    unsigned ellipses;
    unsigned resident_pages, page_loads, page_evictions;
    size_t resident_bytes, peak_resident_bytes;
    unsigned t8_resident_pages;
    size_t t8_resident_bytes;
    int first_bad_page;
    MetroGeTextureProfile texture;
} MetroGeStats;

// A single renderer owns the room texture cache until vtable->destroy().
// The caller may parse TXTR lazily.
Renderer* metro_ge_create_renderer(size_t cache_budget_bytes, bool legacy_batches);
bool metro_ge_open_t8(const char* path, const DataWin* data);

// Call after sceGuStart() and only after the previous list has finished.
void metro_ge_begin_frame(size_t display_list_bytes);
// Submit the last queued batch before issuing direct draw calls or sceGuFinish().
void metro_ge_end_frame(void);
void metro_ge_set_shake(float x, float y);
void metro_ge_postprocess(unsigned room_frame, float radius_noise, float color_noise);

// Draw counters, first_bad_page and texture profiling apply to the current frame.
// Load, eviction and memory high-water counters span the renderer's lifetime.
MetroGeStats metro_ge_stats(void);
void metro_ge_project(float world_x, float world_y, float* screen_x, float* screen_y);

#endif
