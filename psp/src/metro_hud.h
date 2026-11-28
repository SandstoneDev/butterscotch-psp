#ifndef METRO_HUD_H
#define METRO_HUD_H

#include <stdbool.h>

typedef struct {
    int score, ammo, capacity;
    unsigned glyphs;
    bool dead, complete;
} MetroHudStats;

bool metro_hud_load(const char* path);
void metro_hud_free(void);
MetroHudStats metro_hud_draw(unsigned frame, unsigned room_frame, int score, const char* sprite,
                             int ammo, int action, bool dead, bool complete);

#endif
