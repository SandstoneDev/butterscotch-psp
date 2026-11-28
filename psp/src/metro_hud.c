#include "metro_hud.h"

#include <malloc.h>
#include <pspgu.h>
#include <psputils.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    WIDTH = 480, HEIGHT = 272,
    PAGE_SIDE = 256, FIRST_GLYPH = 32, GLYPH_COUNT = 95, MAX_GLYPHS = 160,
    SCORE_FONT = 0, DATE_FONT = 1,
};

typedef struct {
    uint8_t x, y, width, height, advance;
    int8_t bearing;
} Glyph;

typedef struct {
    uint16_t u, v;
    uint32_t color;
    int16_t x, y, z, pad;
} TextVertex;

typedef struct {
    uint32_t color;
    int16_t x, y, z, pad;
} BannerVertex;

static Glyph fonts[2][GLYPH_COUNT];
static uint32_t palette[256] __attribute__((aligned(64)));
static uint8_t* pixels;
static TextVertex text_vertices[MAX_GLYPHS * 2];
static unsigned glyph_count;
static BannerVertex banners[8];
static unsigned banner_count;
static int visible_score;

bool metro_hud_load(const char* path) {
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    char magic[4];
    pixels = memalign(64, PAGE_SIDE * PAGE_SIDE);
    bool ok = pixels && fread(magic, 1, sizeof(magic), file) == sizeof(magic) &&
              memcmp(magic, "MUI1", sizeof(magic)) == 0 &&
              fread(fonts, 1, sizeof(fonts), file) == sizeof(fonts) &&
              fread(pixels, 1, PAGE_SIDE * PAGE_SIDE, file) == PAGE_SIDE * PAGE_SIDE &&
              fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (ok) {
        for (unsigned i = 0; i < 2; i++) {
            for (unsigned j = 0; j < GLYPH_COUNT; j++) {
                const Glyph* g = &fonts[i][j];
                if ((unsigned)g->x + g->width > PAGE_SIDE || (unsigned)g->y + g->height > PAGE_SIDE)
                    ok = false;
            }
        }
    }
    if (!ok) {
        metro_hud_free();
        return false;
    }
    for (unsigned i = 0; i < 256; i++) palette[i] = (i << 24) | 0x00FFFFFFu;
    sceKernelDcacheWritebackRange(pixels, PAGE_SIDE * PAGE_SIDE);
    sceKernelDcacheWritebackRange(palette, sizeof(palette));
    return true;
}

void metro_hud_free(void) {
    free(pixels);
    pixels = NULL;
}

static const Glyph* glyph(unsigned font, unsigned char c) {
    if (c < FIRST_GLYPH || c >= FIRST_GLYPH + GLYPH_COUNT) c = '?';
    return &fonts[font][c - FIRST_GLYPH];
}

static float text_width(unsigned font, const char* text, float scale) {
    unsigned width = 0;
    for (; *text; text++) width += glyph(font, (unsigned char)*text)->advance;
    return width * scale;
}

static void text_at(unsigned font, const char* text, float x, float y, float scale, uint32_t color) {
    for (; *text; text++) {
        unsigned char c = (unsigned char)*text;
        const Glyph* g = glyph(font, c);
        if (c != ' ' && g->width && g->height && glyph_count < MAX_GLYPHS) {
            float left = x + g->bearing * scale;
            TextVertex* v = &text_vertices[glyph_count++ * 2];
            v[0] = (TextVertex){g->x, g->y, color, (int16_t)left, (int16_t)y, 0, 0};
            v[1] = (TextVertex){g->x + g->width, g->y + g->height, color,
                                (int16_t)(left + g->width * scale), (int16_t)(y + g->height * scale), 0, 0};
        }
        x += g->advance * scale;
    }
}

static void banner(int x, int y, int w, int h) {
    banners[banner_count++] = (BannerVertex){0xFF000000u, x, y, 0, 0};
    banners[banner_count++] = (BannerVertex){0xFF000000u, x + w, y + h, 0, 0};
}

static int weapon_capacity(const char* name) {
    static const struct { const char* name; uint8_t rounds; } guns[] = {
        {"M16", 24}, {"Uzi", 30}, {"Scorpion", 20}, {"Magnum", 6},
        {"SilencedUzi", 30}, {"Shotgun", 6}, {"DoubleBarrel", 2},
        {"DoubleBarrel1", 2}, {"DoubleBarrel2", 2}, {"Silencer", 13}, {"MP5", 32},
    };
    if (!name) return 0;
    if (strncmp(name, "sprPWalk", 8) == 0) name += 8;
    else if (strncmp(name, "sprPAttack", 10) == 0) name += 10;
    else return 0;
    for (unsigned i = 0; i < sizeof(guns) / sizeof(guns[0]); i++) {
        if (strcmp(name, guns[i].name) == 0) return guns[i].rounds;
    }
    return 0;
}

static uint32_t hud_color(unsigned frame) {
    unsigned wave = frame % 120;
    if (wave >= 60) wave = 120 - wave;
    unsigned mix = wave * 255u / 60u;
    return 0xFFFF0000u | ((255u - mix / 2u) << 8) | (128u + mix / 2u);
}

static void submit_hud(void) {
    size_t banner_bytes = banner_count * sizeof(*banners);
    BannerVertex* backgrounds = sceGuGetMemory((int)banner_bytes);
    memcpy(backgrounds, banners, banner_bytes);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                   (int)banner_count, NULL, backgrounds);

    size_t text_bytes = glyph_count * 2 * sizeof(*text_vertices);
    TextVertex* vertices = sceGuGetMemory((int)text_bytes);
    memcpy(vertices, text_vertices, text_bytes);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
    sceGuClutLoad(32, palette);
    sceGuTexMode(GU_PSM_T8, 0, 0, GU_FALSE);
    sceGuTexImage(0, PAGE_SIDE, PAGE_SIDE, PAGE_SIDE, pixels);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                   (int)glyph_count * 2, NULL, vertices);
    sceGuTexMode(GU_PSM_8888, 0, 0, GU_FALSE);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);
}

MetroHudStats metro_hud_draw(unsigned frame, unsigned room_frame, int score, const char* sprite,
                             int ammo, int action, bool dead, bool complete) {
    int capacity = weapon_capacity(sprite);
    MetroHudStats stats = {.score = score, .ammo = ammo, .capacity = capacity, .dead = dead, .complete = complete};
    if (!pixels) return stats;

    glyph_count = banner_count = 0;
    if (room_frame == 0 || visible_score > score) visible_score = score;
    int remaining = score - visible_score;
    if (remaining > 0) visible_score += remaining > 1000 ? 500 : remaining > 200 ? 100 : remaining > 20 ? 20 : 1;
    uint32_t color = hud_color(frame);
    char points[24];
    snprintf(points, sizeof(points), "%dpts", visible_score);
    const char* top = dead ? "YOU'RE DEAD!" : complete ? "FLOOR CLEAR!" : points;
    int top_width = (int)text_width(SCORE_FONT, top, 1.0f);
    int top_x = WIDTH - top_width - 13;
    banner(top_x - 6, 8, WIDTH - top_x + 6, 24);
    text_at(SCORE_FONT, top, top_x + 1, 12, 1.0f, 0xFF602840u);
    text_at(SCORE_FONT, top, top_x, 11, 1.0f, color);

    char rounds[24];
    snprintf(rounds, sizeof(rounds), "%d/%d rnds", ammo, capacity);
    const char* bottom = dead ? "SELECT TO RESTART" : capacity ? rounds : NULL;
    if (bottom) {
        int width = (int)text_width(SCORE_FONT, bottom, 1.0f);
        banner(0, HEIGHT - 37, width + 22, 25);
        text_at(SCORE_FONT, bottom, 13, HEIGHT - 33, 1.0f, 0xFF602840u);
        text_at(SCORE_FONT, bottom, 12, HEIGHT - 34, 1.0f, color);
    }

    const char* hint = action == 1 ? "UP TO FINISH" : action == 2 ? "L TO PICK UP" : NULL;
    if (hint && !dead && !complete) {
        int w = (int)text_width(SCORE_FONT, hint, 0.75f);
        int x = (WIDTH - w) / 2;
        banner(x - 6, HEIGHT - 20, w + 12, 20);
        text_at(SCORE_FONT, hint, x, HEIGHT - 17, 0.75f, color);
    }

    if (room_frame < 96 && !dead) {
        const char* name = "Brickell Metro Station";
        float x = (WIDTH - text_width(DATE_FONT, name, 1.0f)) * 0.5f;
        unsigned alpha = room_frame < 12 ? room_frame * 255u / 12u :
                         room_frame > 72 ? (96u - room_frame) * 255u / 24u : 255u;
        text_at(DATE_FONT, name, x + 1, 191, 1.0f, alpha << 24);
        text_at(DATE_FONT, name, x, 190, 1.0f, (alpha << 24) | 0xFFFFFFu);
    }
    submit_hud();
    stats.glyphs = glyph_count;
    return stats;
}
