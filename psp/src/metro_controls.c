#include "metro_controls.h"

#include <math.h>
#include <stddef.h>

static void update_movement(RunnerKeyboardState* keyboard, unsigned buttons, unsigned previous,
                            const int keys[4]) {
    static const unsigned directions[] = {
        PSP_CTRL_SQUARE, PSP_CTRL_TRIANGLE, PSP_CTRL_CIRCLE, PSP_CTRL_CROSS,
    };
    for (size_t i = 0; i < sizeof(directions) / sizeof(directions[0]); i++) {
        unsigned button = directions[i];
        if ((buttons ^ previous) & button) {
            if (buttons & button)
                RunnerKeyboard_onKeyDown(keyboard, keys[i]);
            else
                RunnerKeyboard_onKeyUp(keyboard, keys[i]);
        }
    }
}

void Metro_updateMovement(RunnerKeyboardState* keyboard, unsigned buttons, unsigned previous) {
    static const int keys[] = {37, 38, 39, 40};
    update_movement(keyboard, buttons, previous, keys);
}

void Metro_updateGameMovement(RunnerKeyboardState* keyboard, unsigned buttons, unsigned previous) {
    static const int keys[] = {'A', 'W', 'D', 'S'};
    update_movement(keyboard, buttons, previous, keys);
}

void Metro_updateAim(MetroAim* aim, uint8_t lx, uint8_t ly) {
    enum { STICK_CENTER = 128, DEAD_ZONE = 24 };
    int x = lx - STICK_CENTER;
    int y = ly - STICK_CENTER;
    int radius_squared = x * x + y * y;
    aim->active = radius_squared >= DEAD_ZONE * DEAD_ZONE;
    if (aim->active) {
        float inverse_length = 1.0f / sqrtf((float)radius_squared);
        aim->x = x * inverse_length;
        aim->y = y * inverse_length;
    }
}

unsigned Metro_stickMovement(uint8_t lx, uint8_t ly) {
    int x = (int)lx - 128, y = (int)ly - 128;
    if (x * x + y * y < 24 * 24) return 0;
    float ax = fabsf((float)x), ay = fabsf((float)y);
    unsigned movement = 0;
    // Eight original keyboard directions, with equal-width angular sectors.
    if (ax >= ay * 0.41421356f) movement |= x < 0 ? PSP_CTRL_SQUARE : PSP_CTRL_CIRCLE;
    if (ay >= ax * 0.41421356f) movement |= y < 0 ? PSP_CTRL_TRIANGLE : PSP_CTRL_CROSS;
    return movement;
}

bool Metro_aimAt(MetroAim* aim, float px, float py, float tx, float ty) {
    float dx = tx - px, dy = ty - py;
    float length_squared = dx * dx + dy * dy;
    if (!isfinite(length_squared) || length_squared < 0.0001f) return false;
    float inverse_length = 1.0f / sqrtf(length_squared);
    aim->x = dx * inverse_length;
    aim->y = dy * inverse_length;
    aim->active = true;
    return true;
}
