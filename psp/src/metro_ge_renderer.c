#include "metro_ge.h"
#include "metro_profile.h"

#include "noop_renderer.h"
#include "stb_image.h"

#include <limits.h>
#include <malloc.h>
#include <math.h>
#include <pspgu.h>
#include <pspthreadman.h>
#include <psputils.h>
#include <stdlib.h>
#include <string.h>

enum {
    SCREEN_WIDTH = 480,
    SCREEN_HEIGHT = 272,
    CACHE_SLOTS = 64,
    BATCH_SPRITES = 256,
    VERTEX_ARENA_BYTES = 128 * 1024,
    // Leave room for the HUD's text batch, its banners, and the reticle.
    LIST_RESERVE = 8192,
    MAX_PNG_BYTES = 2 * 1024 * 1024,
    PNG_HEADER_BYTES = 24,
    T8_PAGES = 3,
    T8_PALETTE_BYTES = 256 * 4,
    VIGNETTE_SEGMENTS = 24,
};

typedef struct {
    int asset;
    bool pinned;
    uint64_t last_used;
} CacheSlot;

typedef struct {
    uint64_t denied_frame;
    uint16_t width, height;
    uint8_t slot_plus_one;
    bool invalid;
} PageProbe;

typedef struct {
    uint32_t width, height, png_offset, png_bytes, offset;
} T8Entry;

typedef struct {
    uint16_t u, v;
    int16_t x, y, z;
} SpriteVertex;

typedef struct {
    float scale, left, top;
    int clip_left, clip_top, clip_right, clip_bottom;
    float angle, sine, cosine, center_x, center_y;
    float cull_left, cull_top, cull_right, cull_bottom;
} Projection;

typedef struct {
    uint32_t color;
    float x, y, z;
} ColorVertex;

static uint16_t quad_indices[BATCH_SPRITES * 6] __attribute__((aligned(64)));
static float vignette_ring[VIGNETTE_SEGMENTS + 1][2];
static float ellipse_ring[16][65][2];

static struct {
    Renderer* renderer;
    RendererVtable vtable;
    void (*destroy)(Renderer*);
    MetroGePage pages[CACHE_SLOTS];
    CacheSlot slots[CACHE_SLOTS];
    PageProbe* probes;
    FILE* t8_file;
    T8Entry t8_pages[T8_PAGES];
    MetroGeAtlas atlas;
    size_t cache_budget, list_capacity, pinned_bytes;
    uint64_t use_counter, frame_number;
    bool probe_alloc_failed;
    MetroGeStats stats;
    Projection projection, world;
    union {
        SpriteVertex plain[BATCH_SPRITES * 4];
        MetroGeQuadVertex colored[BATCH_SPRITES * 4];
    } scratch;
    uint8_t* vertex_arena;
    size_t arena_used;
    void* batch_vertices;
    unsigned batch_count, batch_parts;
    bool legacy_batches, batch_colored, batch_in_arena, texture_modulate;
    unsigned blend_mode, batch_blend_mode, ge_blend_mode;
    float sprite_radians, sprite_sine, sprite_cosine;
    float shake_x, shake_y;
} ge;

static void rotate_point(const Projection* p, float* x, float* y) {
    if (p->angle == 0.0f) return;
    float dx = *x - p->center_x;
    float dy = *y - p->center_y;
    *x = p->center_x + dx * p->cosine + dy * p->sine;
    *y = p->center_y - dx * p->sine + dy * p->cosine;
}

static size_t page_bytes(const MetroGePage* page) {
    size_t pixels = (size_t)page->width * page->height;
    return page->palette ? pixels + T8_PALETTE_BYTES : pixels * 4;
}

static void free_slot(int slot) {
    MetroGePage* page = &ge.pages[slot];
    size_t bytes = page_bytes(page);
    ge.stats.resident_bytes -= bytes;
    ge.stats.resident_pages--;
    if (page->palette) {
        ge.stats.t8_resident_bytes -= bytes;
        ge.stats.t8_resident_pages--;
        free((void*)page->palette);
    } else {
        free((void*)page->pixels);
    }
    *page = (MetroGePage){0};
    if (ge.probes) ge.probes[ge.slots[slot].asset].slot_plus_one = 0;
    ge.slots[slot] = (CacheSlot){.asset = -1};
}

static void destroy_renderer(Renderer* renderer) {
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (ge.pages[i].pixels) free_slot(i);
    }
    free(ge.probes);
    free(ge.vertex_arena);
    if (ge.t8_file) fclose(ge.t8_file);
    ge.destroy(renderer);
    ge.renderer = NULL;
}

bool metro_ge_open_t8(const char* path, const DataWin* data) {
    if (!path || ge.t8_file || data->txtr.count < T8_PAGES) return false;
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    // The packer writes these fixed-width fields in the PSP's little-endian order.
    struct {
        char magic[4];
        uint32_t pages, wad_bytes;
    } header;
    T8Entry entries[T8_PAGES];
    bool valid = fread(&header, sizeof(header), 1, file) == 1 &&
                 memcmp(header.magic, "MT81", 4) == 0 &&
                 header.pages == T8_PAGES && header.wad_bytes == data->fileSize &&
                 fread(entries, sizeof(entries), 1, file) == 1;
    size_t expected = sizeof(header) + sizeof(entries);
    for (unsigned i = 0; valid && i < T8_PAGES; i++) {
        const T8Entry* entry = &entries[i];
        const Texture* png = &data->txtr.textures[i];
        unsigned w = entry->width, h = entry->height;
        valid = w >= 16 && w <= 512 && !(w & (w - 1)) &&
                h >= 8 && h <= 512 && !(h & (h - 1)) &&
                entry->offset == expected && png->present &&
                entry->png_offset == png->blobOffset && entry->png_bytes == png->blobSize;
        if (valid) expected += (size_t)w * h + T8_PALETTE_BYTES;
    }
    valid = valid && fseek(file, 0, SEEK_END) == 0 && ftell(file) == (long)expected;
    if (!valid) {
        fclose(file);
        return false;
    }
    memcpy(ge.t8_pages, entries, sizeof(entries));
    ge.t8_file = file;
    return true;
}

static bool read_texture(DataWin* data, const Texture* texture, unsigned char* buffer, size_t size) {
    FILE* file = data->lazyLoadFile;
    size_t offset = texture->blobOffset;
    if (!file || !offset || offset > LONG_MAX || offset > data->fileSize ||
        texture->blobSize > data->fileSize - offset || size > texture->blobSize) return false;

    uint32_t begin = sceKernelGetSystemTimeLow();
    long previous = ftell(file);
    size_t read = 0;
    bool restored = false;
    if (previous >= 0) {
        if (fseek(file, (long)offset, SEEK_SET) == 0) {
            read = fread(buffer, 1, size, file);
            ge.stats.texture.reads++;
            ge.stats.texture.read_bytes += read;
        }
        restored = fseek(file, previous, SEEK_SET) == 0;
    }
    ge.stats.texture.read_us += sceKernelGetSystemTimeLow() - begin;
    return restored && read == size;
}

static uint32_t read_be32(const unsigned char* bytes) {
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
           (uint32_t)bytes[2] << 8 | (uint32_t)bytes[3];
}

static bool probe_page(DataWin* data, const Texture* texture, PageProbe* probe) {
    static const unsigned char prefix[] = {
        0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R',
    };
    unsigned char header[PNG_HEADER_BYTES];
    const unsigned char* png = texture->blobData;
    if (texture->present && texture->blobSize >= PNG_HEADER_BYTES &&
        texture->blobSize <= MAX_PNG_BYTES) {
        if (!png) {
            if (!read_texture(data, texture, header, sizeof(header))) {
                ge.stats.texture.io_errors++;
                return false;
            }
            png = header;
        }
        if (memcmp(png, prefix, sizeof(prefix)) == 0) {
            uint32_t width = read_be32(png + 16);
            uint32_t height = read_be32(png + 20);
            if (width >= 4 && width <= 512 && !(width & (width - 1)) &&
                height >= 1 && height <= 512 && !(height & (height - 1))) {
                probe->width = (uint16_t)width;
                probe->height = (uint16_t)height;
                return true;
            }
        }
    }
    ge.stats.texture.bad_header++;
    probe->invalid = true;
    return false;
}

static int find_room_for_page(size_t bytes) {
    // Nothing submitted to the active GE list can be evicted before its sync.
    if (bytes > ge.cache_budget - ge.pinned_bytes) return -1;
    for (;;) {
        int free_index = -1;
        int oldest = -1;
        for (int i = 0; i < CACHE_SLOTS; i++) {
            if (!ge.pages[i].pixels) {
                free_index = i;
            } else if (!ge.slots[i].pinned &&
                       (oldest < 0 || ge.slots[i].last_used < ge.slots[oldest].last_used)) {
                oldest = i;
            }
        }
        if (free_index >= 0 && bytes <= ge.cache_budget - ge.stats.resident_bytes) return free_index;
        if (oldest < 0) return -1;
        free_slot(oldest);
        ge.stats.page_evictions++;
    }
}

static void store_page(int slot, int asset, MetroGePage page) {
    size_t bytes = page_bytes(&page);
    ge.pages[slot] = page;
    ge.slots[slot].asset = asset;
    ge.probes[asset].slot_plus_one = (uint8_t)(slot + 1);
    ge.stats.page_loads++;
    ge.stats.resident_pages++;
    ge.stats.resident_bytes += bytes;
    if (page.palette) {
        ge.stats.t8_resident_pages++;
        ge.stats.t8_resident_bytes += bytes;
        ge.stats.texture.t8_loads++;
    } else {
        ge.stats.texture.png_loads++;
    }
    if (ge.stats.resident_bytes > ge.stats.peak_resident_bytes)
        ge.stats.peak_resident_bytes = ge.stats.resident_bytes;
}

static int load_t8_page(int asset) {
    T8Entry* entry = &ge.t8_pages[asset];
    size_t bytes = (size_t)entry->width * entry->height + T8_PALETTE_BYTES;
    uint32_t begin = sceKernelGetSystemTimeLow();
    int slot = find_room_for_page(bytes);
    ge.stats.texture.admit_us += sceKernelGetSystemTimeLow() - begin;
    if (slot < 0) {
        ge.stats.texture.budget_denied++;
        return -1;
    }
    unsigned char* aligned = memalign(64, bytes);
    if (!aligned) {
        ge.stats.texture.alloc_errors++;
        return -1;
    }
    begin = sceKernelGetSystemTimeLow();
    size_t read = 0;
    if (fseek(ge.t8_file, (long)entry->offset, SEEK_SET) == 0) {
        read = fread(aligned, 1, bytes, ge.t8_file);
        ge.stats.texture.reads++;
        ge.stats.texture.read_bytes += read;
    }
    ge.stats.texture.read_us += sceKernelGetSystemTimeLow() - begin;
    if (read != bytes) {
        free(aligned);
        ge.stats.texture.io_errors++;
        entry->offset = 0; // Use the WAD texture on a failed native read.
        return -1;
    }
    begin = sceKernelGetSystemTimeLow();
    sceKernelDcacheWritebackRange(aligned, (unsigned)bytes);
    ge.stats.texture.upload_us += sceKernelGetSystemTimeLow() - begin;
    store_page(slot, asset, (MetroGePage){
        .pixels = aligned + T8_PALETTE_BYTES, .palette = (const uint32_t*)aligned,
        .width = (int)entry->width, .height = (int)entry->height,
    });
    return slot;
}

static int load_page(DataWin* data, int asset, PageProbe* probe) {
    const Texture* texture = &data->txtr.textures[asset];
    if (!probe->width && !probe_page(data, texture, probe)) return -1;

    // Use cached IHDR dimensions to reject a page before reading its payload.
    size_t bytes = (size_t)probe->width * probe->height * 4;
    uint32_t begin = sceKernelGetSystemTimeLow();
    int slot = find_room_for_page(bytes);
    ge.stats.texture.admit_us += sceKernelGetSystemTimeLow() - begin;
    if (slot < 0) {
        ge.stats.texture.budget_denied++;
        return -1;
    }

    unsigned char* buffer = NULL;
    const unsigned char* png = texture->blobData;
    if (!png) {
        buffer = malloc(texture->blobSize);
        if (!buffer) {
            ge.stats.texture.alloc_errors++;
            return -1;
        }
        if (!read_texture(data, texture, buffer, texture->blobSize)) {
            ge.stats.texture.io_errors++;
            free(buffer);
            return -1;
        }
        png = buffer;
    }

    int decoded_width, decoded_height;
    begin = sceKernelGetSystemTimeLow();
    unsigned char* decoded = stbi_load_from_memory(png, (int)texture->blobSize,
                                                    &decoded_width, &decoded_height, NULL, 4);
    ge.stats.texture.decode_us += sceKernelGetSystemTimeLow() - begin;
    free(buffer);
    if (!decoded || decoded_width != probe->width || decoded_height != probe->height) {
        ge.stats.texture.decode_errors++;
        stbi_image_free(decoded);
        return -1;
    }
    begin = sceKernelGetSystemTimeLow();
    void* aligned = memalign(64, bytes);
    if (aligned) {
        memcpy(aligned, decoded, bytes);
        sceKernelDcacheWritebackRange(aligned, (unsigned)bytes);
    }
    stbi_image_free(decoded);
    ge.stats.texture.upload_us += sceKernelGetSystemTimeLow() - begin;
    if (!aligned) {
        ge.stats.texture.alloc_errors++;
        return -1;
    }
    store_page(slot, asset, (MetroGePage){.pixels = aligned, .width = probe->width, .height = probe->height});
    return slot;
}

static int cache_miss(DataWin* data, int asset) {
    METRO_DRAW_SCOPE(METRO_DRAW_TEXTURE);
    ge.stats.texture.misses++;
    if (ge.probe_alloc_failed) {
        ge.stats.texture.repeat_denied++;
        return -1;
    }
    if (!ge.probes) {
        ge.probes = calloc(data->txtr.count, sizeof(*ge.probes));
        if (!ge.probes) {
            ge.stats.texture.alloc_errors++;
            ge.probe_alloc_failed = true;
            return -1;
        }
    }
    PageProbe* probe = &ge.probes[asset];
    if (probe->invalid || probe->denied_frame == ge.frame_number) {
        ge.stats.texture.repeat_denied++;
        return -1;
    }
    int slot;
    if ((unsigned)asset < T8_PAGES && ge.t8_pages[asset].offset) {
        slot = load_t8_page(asset);
        if (!ge.t8_pages[asset].offset) slot = load_page(data, asset, probe);
    } else {
        slot = load_page(data, asset, probe);
    }
    if (slot < 0) probe->denied_frame = ge.frame_number;
    return slot;
}

static bool list_fits(size_t payload) {
    size_t used = (size_t)sceGuCheckList();
    return used <= ge.list_capacity && payload + LIST_RESERVE <= ge.list_capacity - used;
}

static size_t quad_bytes(bool colored, bool rotated) {
    return colored ? 4 * sizeof(MetroGeQuadVertex) : (rotated ? 4 : 2) * sizeof(SpriteVertex);
}

static void apply_blend_mode(unsigned mode) {
    if (ge.ge_blend_mode == mode) return;
    ge.ge_blend_mode = mode;
    if (mode == bm_add) {
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFF);
    } else if (mode == bm_subtract) {
        sceGuBlendFunc(GU_ADD, GU_FIX, GU_ONE_MINUS_OTHER_COLOR, 0, 0);
    } else {
        sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    }
}

static void set_texture_modulate(bool modulate) {
    if (ge.texture_modulate == modulate) return;
    sceGuTexFunc(modulate ? GU_TFX_MODULATE : GU_TFX_REPLACE, GU_TCC_RGBA);
    ge.texture_modulate = modulate;
}

static void begin_batch(bool colored, bool rotated) {
    ge.batch_colored = colored;
    ge.batch_blend_mode = ge.blend_mode;
    ge.batch_in_arena = ge.vertex_arena &&
                        BATCH_SPRITES * quad_bytes(colored, rotated) <= VERTEX_ARENA_BYTES - ge.arena_used;
    if (ge.batch_in_arena) {
        ge.batch_vertices = ge.vertex_arena + ge.arena_used;
    } else {
        ge.batch_vertices = colored ? (void*)ge.scratch.colored : (void*)ge.scratch.plain;
    }
}

static void flush_batch(void) {
    if (!ge.batch_count) return;
    bool rotated = ge.projection.angle != 0.0f;
    size_t bytes = ge.batch_count * quad_bytes(ge.batch_colored, rotated);
    size_t inline_bytes = ge.batch_in_arena ? 0 : (bytes + 3u) & ~(size_t)3u;
    size_t list_start = (size_t)sceGuCheckList();
    if (list_start <= ge.list_capacity && inline_bytes + 96 + LIST_RESERVE <= ge.list_capacity - list_start) {
        void* vertices = ge.batch_vertices;
        if (ge.batch_in_arena) {
            // DIRECT lists can consume the batch as soon as sceGuDrawArray advances the stall.
            // The frame starts a new arena only after the previous list has finished.
            sceKernelDcacheWritebackRange(vertices, bytes);
            ge.arena_used += (bytes + 63u) & ~(size_t)63u;
            ge.stats.arena_draws++;
        } else {
            vertices = sceGuGetMemory((int)bytes);
            memcpy(vertices, ge.batch_vertices, bytes);
        }

        apply_blend_mode(ge.batch_blend_mode);
        set_texture_modulate(ge.batch_colored);
        int format = GU_TEXTURE_16BIT | GU_TRANSFORM_2D;
        if (ge.batch_colored) {
            format |= GU_COLOR_8888 | GU_VERTEX_32BITF;
        } else {
            format |= GU_VERTEX_16BIT;
        }
        if (ge.batch_colored || rotated) {
            sceGuDrawArray(GU_TRIANGLES, format | GU_INDEX_16BIT,
                           (int)ge.batch_count * 6, quad_indices, vertices);
        } else {
            sceGuDrawArray(GU_SPRITES, format, (int)ge.batch_count * 2, NULL, vertices);
        }
        if (ge.legacy_batches) set_texture_modulate(false);

        ge.stats.draws++;
        ge.stats.sprite_draws++;
        ge.stats.sprite_words += ((size_t)sceGuCheckList() - list_start - inline_bytes) / 4;
        ge.stats.parts += ge.batch_parts;
        ge.stats.sprites += ge.batch_count - ge.batch_parts;
    } else {
        ge.stats.dropped += ge.batch_count;
    }
    ge.batch_count = ge.batch_parts = 0;
}

static int select_page(DataWin* data, int asset) {
    if (asset < 0 || (uint32_t)asset >= data->txtr.count) return -1;
    int slot = ge.atlas.bound_page;
    if (slot >= 0 && ge.slots[slot].asset == asset) return slot;

    slot = ge.probes ? (int)ge.probes[asset].slot_plus_one - 1 : -1;
    if (slot < 0) slot = cache_miss(data, asset);
    if (slot < 0) return -1;
    flush_batch();
    if (!list_fits(192) || !metro_ge_bind_page(&ge.atlas, slot)) return -1;
    if (!ge.slots[slot].pinned) {
        ge.slots[slot].pinned = true;
        ge.pinned_bytes += page_bytes(&ge.pages[slot]);
    }
    ge.slots[slot].last_used = ++ge.use_counter;
    return slot;
}

static bool quad_visible(const MetroGeQuad* q) {
    float x0 = q->left, x1 = q->right, y0 = q->top, y1 = q->bottom;
    // draw_quad has already validated the screen-space coordinates.
    if (x0 > x1) { float t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { float t = y0; y0 = y1; y1 = t; }
    if (q->angle_deg != 0.0f) {
        float lx = fabsf(x0 - q->pivot_x), rx = fabsf(x1 - q->pivot_x);
        float ty = fabsf(y0 - q->pivot_y), by = fabsf(y1 - q->pivot_y);
        float radius = (lx > rx ? lx : rx) + (ty > by ? ty : by);
        x0 = q->pivot_x - radius;
        x1 = q->pivot_x + radius;
        y0 = q->pivot_y - radius;
        y1 = q->pivot_y + radius;
    }
    return x1 > ge.projection.cull_left && x0 < ge.projection.cull_right &&
           y1 > ge.projection.cull_top && y0 < ge.projection.cull_bottom;
}

static SpriteVertex sprite_vertex(uint16_t u, uint16_t v, float x, float y) {
    rotate_point(&ge.projection, &x, &y);
    return (SpriteVertex){u, v, (int16_t)x, (int16_t)y, 0};
}

static void submit_quad(DataWin* data, const TexturePageItem* item, MetroGeQuad* quad, bool part) {
    if (!ge.list_capacity || !(quad->alpha > 0.0f) || !quad_visible(quad)) return;
    int asset = item->texturePageId;
    int slot = select_page(data, asset);
    if (slot < 0 || quad->u1 > ge.pages[slot].width || quad->v1 > ge.pages[slot].height) {
        if (!ge.stats.dropped) ge.stats.first_bad_page = asset;
        ge.stats.dropped++;
        return;
    }

    bool axis_aligned = quad->angle_deg == 0.0f && (quad->color & 0xFFFFFFu) == 0xFFFFFFu &&
                        quad->alpha >= 1.0f && quad->left < quad->right && quad->top < quad->bottom;
    bool rotated = ge.projection.angle != 0.0f;
    // A rotated, untinted sprite already uses triangles. White modulation lets it
    // share a run with tinted sprites on the same page in their original order.
    bool colored = !axis_aligned || (rotated && !ge.legacy_batches);
    if (ge.batch_count == BATCH_SPRITES ||
        (ge.batch_count && (ge.batch_colored != colored || ge.batch_blend_mode != ge.blend_mode)))
        flush_batch();
    if (!ge.batch_count) begin_batch(colored, rotated);
    if (!colored) {
        SpriteVertex* vertices = (SpriteVertex*)ge.batch_vertices + ge.batch_count++ * (rotated ? 4 : 2);
        vertices[0] = sprite_vertex(quad->u0, quad->v0, quad->left, quad->top);
        vertices[1] = sprite_vertex(quad->u1, quad->v1, quad->right, quad->bottom);
        if (rotated) {
            vertices[2] = sprite_vertex(quad->u1, quad->v0, quad->right, quad->top);
            vertices[3] = sprite_vertex(quad->u0, quad->v1, quad->left, quad->bottom);
        }
        ge.batch_parts += part;
        return;
    }

    MetroGeQuadVertex* vertices = (MetroGeQuadVertex*)ge.batch_vertices + ge.batch_count++ * 4;
    if (axis_aligned) {
        const SpriteVertex corners[4] = {
            sprite_vertex(quad->u0, quad->v0, quad->left, quad->top),
            sprite_vertex(quad->u1, quad->v1, quad->right, quad->bottom),
            sprite_vertex(quad->u1, quad->v0, quad->right, quad->top),
            sprite_vertex(quad->u0, quad->v1, quad->left, quad->bottom),
        };
        // Keep the 16-bit position quantization of the original triangle path.
        for (unsigned i = 0; i < 4; i++) {
            const SpriteVertex* v = &corners[i];
            vertices[i] = (MetroGeQuadVertex){v->u, v->v, 0xFFFFFFFFu, v->x, v->y, 0.0f};
        }
        ge.batch_parts += part;
        return;
    }

    float pivot_x = quad->pivot_x;
    float pivot_y = quad->pivot_y;
    rotate_point(&ge.projection, &quad->pivot_x, &quad->pivot_y);
    quad->left += quad->pivot_x - pivot_x;
    quad->right += quad->pivot_x - pivot_x;
    quad->top += quad->pivot_y - pivot_y;
    quad->bottom += quad->pivot_y - pivot_y;
    float sine = ge.projection.sine, cosine = ge.projection.cosine;
    if (ge.legacy_batches || quad->angle_deg != 0.0f) {
        float radians = (quad->angle_deg + ge.projection.angle) * 0.01745329252f;
        if (radians != ge.sprite_radians) {
            ge.sprite_radians = radians;
            ge.sprite_sine = radians != 0.0f ? sinf(radians) : 0.0f;
            ge.sprite_cosine = radians != 0.0f ? cosf(radians) : 1.0f;
        }
        sine = ge.sprite_sine;
        cosine = ge.sprite_cosine;
    }
    metro_ge_quad_vertices(quad, sine, cosine, vertices);
    ge.batch_parts += part;
}

static void draw_quad(Renderer* renderer, const TexturePageItem* item,
                      float u, float v, float w, float h, float x, float y, float width, float height,
                      float angle, float pivot_x, float pivot_y, uint32_t color, float alpha, bool part) {
    if (!(u >= 0.0f && v >= 0.0f && w > 0.0f && h > 0.0f &&
          u + w <= item->sourceWidth && v + h <= item->sourceHeight) ||
        item->sourceX + u + w > 512 || item->sourceY + v + h > 512) return;
    Projection p = ge.projection;
    MetroGeQuad quad = {
        .u0 = (uint16_t)(item->sourceX + u), .v0 = (uint16_t)(item->sourceY + v),
        .u1 = (uint16_t)(item->sourceX + u + w), .v1 = (uint16_t)(item->sourceY + v + h),
        .left = p.left + x * p.scale, .top = p.top + y * p.scale,
        .right = p.left + (x + width) * p.scale, .bottom = p.top + (y + height) * p.scale,
        .pivot_x = p.left + pivot_x * p.scale, .pivot_y = p.top + pivot_y * p.scale,
        .angle_deg = angle, .color = color, .alpha = alpha,
    };
    if (!isfinite(quad.left) || !isfinite(quad.top) || !isfinite(quad.right) || !isfinite(quad.bottom) ||
        !isfinite(quad.pivot_x) || !isfinite(quad.pivot_y) || !isfinite(angle)) return;
    if (quad.left < -32760 || quad.left > 32760 || quad.right < -32760 || quad.right > 32760 ||
        quad.top < -32760 || quad.top > 32760 || quad.bottom < -32760 || quad.bottom > 32760) return;
    submit_quad(renderer->dataWin, item, &quad, part);
}

static const TexturePageItem* get_item(Renderer* renderer, int32_t index) {
    const Tpag* tpag = &renderer->dataWin->tpag;
    if (index < 0 || (uint32_t)index >= tpag->count || !tpag->items[index].present) return NULL;
    return &tpag->items[index];
}

static void draw_sprite(Renderer* renderer, int32_t index, float x, float y,
                        float origin_x, float origin_y, float scale_x, float scale_y,
                        float angle, uint32_t color, float alpha) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    const TexturePageItem* item = get_item(renderer, index);
    if (!item) return;
    draw_quad(renderer, item, 0, 0, item->sourceWidth, item->sourceHeight,
              x + (item->targetX - origin_x) * scale_x, y + (item->targetY - origin_y) * scale_y,
              item->targetWidth * scale_x, item->targetHeight * scale_y,
              angle, x, y, color, alpha, false);
}

static void draw_part(Renderer* renderer, int32_t index, float u, float v, float w, float h,
                      float x, float y, float scale_x, float scale_y, float angle,
                      float pivot_x, float pivot_y, uint32_t color, float alpha) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    const TexturePageItem* item = get_item(renderer, index);
    if (!item) return;
    draw_quad(renderer, item, u, v, w, h, x, y, w * scale_x, h * scale_y,
              angle, pivot_x, pivot_y, color, alpha, true);
}

static int clip_coordinate(int value, int max) {
    if (value < 0) return 0;
    return value > max ? max : value;
}

static void set_projection(int32_t view_x, int32_t view_y, int32_t view_w, int32_t view_h,
                           int32_t port_x, int32_t port_y, int32_t port_w, int32_t port_h,
                           float angle) {
    flush_batch();
    if (view_w <= 0 || view_h <= 0 || port_w <= 0 || port_h <= 0) {
        ge.projection = (Projection){0};
        return;
    }
    float scale = fminf((float)port_w / view_w, (float)port_h / view_h);
    if (!isfinite(angle)) angle = 0.0f;
    float radians = angle * 0.01745329252f;
    float sine = angle != 0.0f ? sinf(radians) : 0.0f;
    float cosine = angle != 0.0f ? cosf(radians) : 1.0f;
    ge.projection = (Projection){
        .scale = scale,
        .left = port_x + (port_w - view_w * scale) * 0.5f - view_x * scale,
        .top = port_y + (port_h - view_h * scale) * 0.5f - view_y * scale,
        .clip_left = clip_coordinate(port_x, SCREEN_WIDTH),
        .clip_top = clip_coordinate(port_y, SCREEN_HEIGHT),
        .clip_right = clip_coordinate(port_x + port_w, SCREEN_WIDTH),
        .clip_bottom = clip_coordinate(port_y + port_h, SCREEN_HEIGHT),
        .angle = angle, .sine = sine, .cosine = cosine,
        .center_x = port_x + port_w * 0.5f, .center_y = port_y + port_h * 0.5f,
    };
    float margin = (fabsf(sine) + 1.0f - cosine) * (port_w + port_h) * 0.5f;
    ge.projection.cull_left = ge.projection.clip_left - margin;
    ge.projection.cull_top = ge.projection.clip_top - margin;
    ge.projection.cull_right = ge.projection.clip_right + margin;
    ge.projection.cull_bottom = ge.projection.clip_bottom + margin;
    sceGuScissor(ge.projection.clip_left, ge.projection.clip_top,
                 ge.projection.clip_right, ge.projection.clip_bottom);
}

static void begin_view(Renderer* renderer, int32_t view_x, int32_t view_y,
                       int32_t view_w, int32_t view_h, int32_t port_x, int32_t port_y,
                       int32_t port_w, int32_t port_h, float angle) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    set_projection(view_x, view_y, view_w, view_h, port_x, port_y, port_w, port_h, angle);
    ge.projection.left -= ge.shake_x * ge.projection.scale;
    ge.projection.top -= ge.shake_y * ge.projection.scale;
    ge.world = ge.projection;
}

static void end_pass(Renderer* renderer) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    flush_batch();
}

static void begin_gui(Renderer* renderer, int32_t width, int32_t height, int32_t x,
                      int32_t y, int32_t port_w, int32_t port_h, int32_t surface) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    (void)surface;
    set_projection(0, 0, width, height, x, y, port_w, port_h, 0.0f);
}

static void clear_screen(Renderer* renderer, uint32_t color, float alpha) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    (void)alpha;
    flush_batch();
    apply_blend_mode(ge.blend_mode);
    sceGuClearColor(0xFF000000u | (color & 0xFFFFFFu));
    sceGuClear(GU_COLOR_BUFFER_BIT);
}

static int32_t get_blend_mode(Renderer* renderer) {
    (void)renderer;
    return (int32_t)ge.blend_mode;
}

static void set_blend_mode(Renderer* renderer, int32_t mode) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    if (mode != bm_add && mode != bm_subtract) mode = bm_normal;
    // A blend change only needs a GE command when geometry uses it.
    ge.blend_mode = (unsigned)mode;
}

static ColorVertex color_vertex(const Projection* p, float x, float y, uint32_t color) {
    x = p->left + x * p->scale;
    y = p->top + y * p->scale;
    rotate_point(p, &x, &y);
    return (ColorVertex){color, x, y, 0.0f};
}

static ColorVertex* shape_vertices(unsigned count) {
    if (!ge.list_capacity) return NULL;
    flush_batch();
    if (!list_fits(count * sizeof(ColorVertex) + 64)) {
        ge.stats.dropped++;
        return NULL;
    }
    return sceGuGetMemory((int)(count * sizeof(ColorVertex)));
}

static void submit_shape(int primitive, unsigned count, const ColorVertex* vertices) {
    apply_blend_mode(ge.blend_mode);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(primitive, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
                   (int)count, NULL, vertices);
    sceGuEnable(GU_TEXTURE_2D);
    ge.stats.draws++;
    ge.stats.shapes++;
}

static void draw_rect_color(Renderer* renderer, float x1, float y1, float x2, float y2,
                            uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4, float alpha,
                            bool outline) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    if (!(alpha > 0.0f) || !isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2)) return;
    unsigned count = outline ? 5 : 4;
    ColorVertex* vertices = shape_vertices(count);
    if (!vertices) return;
    uint32_t a = (uint32_t)(fminf(alpha, 1.0f) * 255.0f + 0.5f) << 24;
    vertices[0] = color_vertex(&ge.projection, x1, y1, (c1 & 0xFFFFFFu) | a);
    vertices[1] = color_vertex(&ge.projection, x2, y1, (c2 & 0xFFFFFFu) | a);
    vertices[2] = color_vertex(&ge.projection, x2, y2, (c3 & 0xFFFFFFu) | a);
    vertices[3] = color_vertex(&ge.projection, x1, y2, (c4 & 0xFFFFFFu) | a);
    if (outline) vertices[4] = vertices[0];
    submit_shape(outline ? GU_LINE_STRIP : GU_TRIANGLE_FAN, count, vertices);
}

static void draw_rect(Renderer* renderer, float x1, float y1, float x2, float y2,
                      uint32_t color, float alpha, bool outline) {
    draw_rect_color(renderer, x1, y1, x2, y2, color, color, color, color, alpha, outline);
}

static uint32_t shape_color(uint32_t color, float alpha) {
    uint32_t opacity = (uint32_t)(fminf(alpha, 1.0f) * 255.0f + 0.5f);
    return (color & 0xFFFFFFu) | (opacity << 24);
}

static void draw_triangle(Renderer* renderer, float x1, float y1, float x2, float y2,
                          float x3, float y3, uint32_t c1, uint32_t c2, uint32_t c3,
                          float alpha, bool outline) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    if (!(alpha > 0.0f) || !isfinite(x1) || !isfinite(y1) || !isfinite(x2) ||
        !isfinite(y2) || !isfinite(x3) || !isfinite(y3)) return;
    ColorVertex* vertices = shape_vertices(outline ? 4 : 3);
    if (!vertices) return;
    vertices[0] = color_vertex(&ge.projection, x1, y1, shape_color(c1, alpha));
    vertices[1] = color_vertex(&ge.projection, x2, y2, shape_color(c2, alpha));
    vertices[2] = color_vertex(&ge.projection, x3, y3, shape_color(c3, alpha));
    if (outline) vertices[3] = vertices[0];
    submit_shape(outline ? GU_LINE_STRIP : GU_TRIANGLES, outline ? 4 : 3, vertices);
}

static void draw_line_color(Renderer* renderer, float x1, float y1, float x2, float y2,
                            float width, uint32_t c1, uint32_t c2, float alpha) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    (void)renderer;
    if (!(alpha > 0.0f) || !(width > 0.0f) || !isfinite(width) ||
        !isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2)) return;
    if (width == 1.0f) {
        ColorVertex* vertices = shape_vertices(2);
        if (!vertices) return;
        vertices[0] = color_vertex(&ge.projection, x1, y1, shape_color(c1, alpha));
        vertices[1] = color_vertex(&ge.projection, x2, y2, shape_color(c2, alpha));
        submit_shape(GU_LINES, 2, vertices);
        return;
    }
    float dx = x2 - x1, dy = y2 - y1;
    float length = sqrtf(dx * dx + dy * dy);
    if (!(length > 0.0f)) return;
    float scale = width * 0.5f / length;
    float ox = -dy * scale, oy = dx * scale;
    ColorVertex* vertices = shape_vertices(4);
    if (!vertices) return;
    uint32_t first = shape_color(c1, alpha), last = shape_color(c2, alpha);
    vertices[0] = color_vertex(&ge.projection, x1 + ox, y1 + oy, first);
    vertices[1] = color_vertex(&ge.projection, x1 - ox, y1 - oy, first);
    vertices[2] = color_vertex(&ge.projection, x2 + ox, y2 + oy, last);
    vertices[3] = color_vertex(&ge.projection, x2 - ox, y2 - oy, last);
    submit_shape(GU_TRIANGLE_STRIP, 4, vertices);
}

static void draw_line(Renderer* renderer, float x1, float y1, float x2, float y2,
                      float width, uint32_t color, float alpha) {
    draw_line_color(renderer, x1, y1, x2, y2, width, color, color, alpha);
}

static void draw_ellipse(Renderer* renderer, float cx, float cy, float rx, float ry,
                         uint32_t center, uint32_t edge, bool outline) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    float alpha = renderer->drawAlpha;
    if (!(alpha > 0.0f) || !isfinite(cx) || !isfinite(cy) ||
        !isfinite(rx) || !isfinite(ry)) return;
    unsigned segments = (unsigned)Renderer_normalizeCirclePrecision(renderer->circlePrecision);
    unsigned count = outline ? segments + 1 : segments + 2;
    ColorVertex* vertices = shape_vertices(count);
    if (!vertices) return;
    unsigned first = outline ? 0 : 1;
    if (!outline) vertices[0] = color_vertex(&ge.projection, cx, cy, shape_color(center, alpha));
    vertices[first] = color_vertex(&ge.projection, cx + rx, cy, shape_color(edge, alpha));
    const float (*ring)[2] = ellipse_ring[segments / 4 - 1];
    for (unsigned i = 1; i <= segments; i++) {
        vertices[first + i] = color_vertex(&ge.projection, cx + rx * ring[i][0],
                                           cy + ry * ring[i][1], shape_color(edge, alpha));
    }
    submit_shape(outline ? GU_LINE_STRIP : GU_TRIANGLE_FAN, count, vertices);
    ge.stats.ellipses++;
}

static uint32_t mix_color(uint32_t from, uint32_t to, float weight) {
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        float first = (float)((from >> shift) & 255u);
        float last = (float)((to >> shift) & 255u);
        result |= (uint32_t)(first + (last - first) * weight + 0.5f) << shift;
    }
    return result;
}

void metro_ge_set_shake(float x, float y) {
    ge.shake_x = x;
    ge.shake_y = y;
}

void metro_ge_postprocess(unsigned room_frame, float radius_noise, float color_noise) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    flush_batch();
    Projection room_projection = ge.projection;
    ge.projection = (Projection){.scale = 1.0f};
    int32_t saved_blend = get_blend_mode(ge.renderer);
    set_blend_mode(ge.renderer, bm_subtract);

    // Metro's room-entry color fade increases by five degrees per Step.
    if (room_frame < 36) {
        float amount = (float)room_frame * (5.0f * 0.01745329252f);
        float cos_weight = 0.5f + 0.5f * cosf(amount);
        float sin_weight = fabsf(sinf(amount));
        uint32_t left = mix_color(0, mix_color(0xFFFF00, 0xFFFFFF, cos_weight), cos_weight);
        uint32_t right = room_frame <= 18 ? 0xFFFFFF :
                         mix_color(0, mix_color(0xFF00FF, 0xFFFFFF, sin_weight), sin_weight);
        draw_rect_color(ge.renderer, -10.0f, -10.0f, SCREEN_WIDTH + 10.0f, SCREEN_HEIGHT + 10.0f,
                        left, right, right, left, 1.0f, false);
    }

    // The original vignette uses a black center and a flickering navy/aqua edge.
    unsigned count = VIGNETTE_SEGMENTS + 2;
    ColorVertex* vertices = shape_vertices(count);
    if (vertices) {
        float x = SCREEN_WIDTH * 0.5f;
        float y = SCREEN_HEIGHT * 0.5f;
        float radius = 288.0f + 24.0f * radius_noise;
        uint32_t edge = 0xFF000000u | mix_color(0x800000, 0xFFFF00, 0.25f + 0.25f * color_noise);
        vertices[0] = (ColorVertex){0xFF000000u, x, y, 0.0f};
        for (unsigned i = 0; i <= VIGNETTE_SEGMENTS; i++) {
            vertices[i + 1] = (ColorVertex){edge, x + radius * vignette_ring[i][0],
                                           y + radius * vignette_ring[i][1], 0.0f};
        }
        submit_shape(GU_TRIANGLE_FAN, count, vertices);
    }

    set_blend_mode(ge.renderer, saved_blend);
    ge.projection = room_projection;
}

Renderer* metro_ge_create_renderer(size_t cache_budget_bytes, bool legacy_batches) {
    if (ge.renderer || !cache_budget_bytes) return NULL;
    memset(&ge, 0, sizeof(ge));
    for (int i = 0; i < CACHE_SLOTS; i++) ge.slots[i].asset = -1;
    ge.renderer = NoopRenderer_create();
    if (!ge.renderer) return NULL;
    ge.sprite_cosine = 1.0f;
    ge.blend_mode = ge.ge_blend_mode = bm_normal;
    ge.cache_budget = cache_budget_bytes;
    ge.legacy_batches = legacy_batches;
    if (!legacy_batches) ge.vertex_arena = memalign(64, VERTEX_ARENA_BYTES);
    ge.atlas = (MetroGeAtlas){ge.pages, CACHE_SLOTS, -1};
    ge.projection = ge.world = (Projection){.scale = 1.0f, .clip_right = SCREEN_WIDTH,
                                            .clip_bottom = SCREEN_HEIGHT, .cull_right = SCREEN_WIDTH,
                                            .cull_bottom = SCREEN_HEIGHT};
    for (unsigned i = 0; i < BATCH_SPRITES; i++) {
        uint16_t v = (uint16_t)(i * 4);
        uint16_t* indices = &quad_indices[i * 6];
        indices[0] = v;     indices[1] = v + 2; indices[2] = v + 3;
        indices[3] = v + 3; indices[4] = v + 2; indices[5] = v + 1;
    }
    sceKernelDcacheWritebackRange(quad_indices, sizeof(quad_indices));
    for (unsigned i = 0; i <= VIGNETTE_SEGMENTS; i++) {
        float angle = (float)i * (6.28318530718f / VIGNETTE_SEGMENTS);
        vignette_ring[i][0] = cosf(angle);
        vignette_ring[i][1] = sinf(angle);
    }
    for (unsigned segments = 4; segments <= 64; segments += 4) {
        float step = 6.2831853f / (float)segments;
        for (unsigned i = 1; i <= segments; i++) {
            float angle = step * (float)i;
            ellipse_ring[segments / 4 - 1][i][0] = cosf(angle);
            ellipse_ring[segments / 4 - 1][i][1] = sinf(angle);
        }
    }
    ge.vtable = *ge.renderer->vtable;
    ge.destroy = ge.vtable.destroy;
    ge.vtable.destroy = destroy_renderer;
    ge.vtable.beginView = begin_view;
    ge.vtable.endView = end_pass;
    ge.vtable.beginGUI = begin_gui;
    ge.vtable.endGUI = end_pass;
    ge.vtable.drawSprite = draw_sprite;
    ge.vtable.drawSpritePart = draw_part;
    ge.vtable.drawTile = NULL; // Use the runner's GMS1 tile-to-atlas path.
    ge.vtable.clearScreen = clear_screen;
    ge.vtable.drawRectangle = draw_rect;
    ge.vtable.drawRectangleColor = draw_rect_color;
    ge.vtable.drawTriangle = draw_triangle;
    ge.vtable.drawLine = draw_line;
    ge.vtable.drawLineColor = draw_line_color;
    ge.vtable.drawEllipseColor = draw_ellipse;
    ge.vtable.gpuGetBlendMode = get_blend_mode;
    ge.vtable.gpuSetBlendMode = set_blend_mode;
    ge.vtable.flush = end_pass;
    ge.renderer->vtable = &ge.vtable;
    return ge.renderer;
}

void metro_ge_begin_frame(size_t display_list_bytes) {
    ge.list_capacity = display_list_bytes;
    ge.batch_count = ge.batch_parts = 0;
    ge.stats.sprites = ge.stats.parts = ge.stats.draws = ge.stats.dropped = ge.stats.shapes = 0;
    ge.stats.sprite_draws = ge.stats.sprite_words = ge.stats.arena_draws = 0;
    ge.stats.ellipses = 0;
    ge.arena_used = 0;
    ge.stats.first_bad_page = -1;
    ge.stats.texture = (MetroGeTextureProfile){0};
    ge.atlas.bound_page = -1;
    ge.pinned_bytes = 0;
    ge.probe_alloc_failed = false;
    ge.frame_number++;
    for (int i = 0; i < CACHE_SLOTS; i++) ge.slots[i].pinned = false;
}

void metro_ge_end_frame(void) {
    METRO_DRAW_SCOPE(METRO_DRAW_GE_BUILD);
    flush_batch();
    set_blend_mode(ge.renderer, bm_normal);
    apply_blend_mode(bm_normal);
    set_texture_modulate(false);
    ge.list_capacity = 0;
    sceGuScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
}

MetroGeStats metro_ge_stats(void) {
    return ge.stats;
}

void metro_ge_project(float world_x, float world_y, float* screen_x, float* screen_y) {
    *screen_x = ge.world.left + world_x * ge.world.scale;
    *screen_y = ge.world.top + world_y * ge.world.scale;
    rotate_point(&ge.world, screen_x, screen_y);
}
