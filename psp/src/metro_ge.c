#include "metro_ge.h"

#include <math.h>
#include <pspgu.h>
#include <stddef.h>

bool metro_ge_bind_page(MetroGeAtlas* atlas, int page) {
    if (page < 0 || (unsigned)page >= atlas->page_count) return false;
    if (page == atlas->bound_page) return true;

    const MetroGePage* texture = &atlas->pages[page];
    int width = texture->width;
    int height = texture->height;
    if (!texture->pixels || ((uintptr_t)texture->pixels & 15u) ||
        width < 4 || width > 512 || (width & (width - 1)) ||
        height < 1 || height > 512 || (height & (height - 1))) return false;

    bool indexed = texture->palette != NULL;
    bool previous_indexed = atlas->bound_page >= 0 && atlas->pages[atlas->bound_page].palette;
    if (atlas->bound_page < 0 || indexed != previous_indexed) {
        sceGuTexMode(indexed ? GU_PSM_T8 : GU_PSM_8888, 0, 0, indexed ? GU_TRUE : GU_FALSE);
        if (indexed) sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
    }
    if (indexed) sceGuClutLoad(32, texture->palette);
    sceGuTexImage(0, width, height, width, texture->pixels);
    atlas->bound_page = page;
    return true;
}

void metro_ge_quad_vertices(const MetroGeQuad* quad, float sine, float cosine,
                            MetroGeQuadVertex vertices[4]) {
    uint32_t alpha = (uint32_t)(fminf(quad->alpha, 1.0f) * 255.0f + 0.5f);
    uint32_t color = (quad->color & 0x00FFFFFFu) | (alpha << 24);

    const float x[4] = {quad->left, quad->right, quad->right, quad->left};
    const float y[4] = {quad->top, quad->bottom, quad->top, quad->bottom};
    const uint16_t u[4] = {quad->u0, quad->u1, quad->u1, quad->u0};
    const uint16_t v[4] = {quad->v0, quad->v1, quad->v0, quad->v1};

    for (unsigned i = 0; i < 4; i++) {
        float dx = x[i] - quad->pivot_x;
        float dy = y[i] - quad->pivot_y;
        vertices[i] = (MetroGeQuadVertex){
            u[i], v[i], color,
            quad->pivot_x + dx * cosine + dy * sine,
            quad->pivot_y - dx * sine + dy * cosine,
            0.0f,
        };
    }
}
