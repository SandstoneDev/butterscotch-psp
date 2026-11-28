#ifndef METRO_CONTROLS_H
#define METRO_CONTROLS_H

#include "runner_keyboard.h"

#include <pspctrl.h>

enum {
    METRO_MOVE_BUTTONS = PSP_CTRL_TRIANGLE | PSP_CTRL_CROSS | PSP_CTRL_SQUARE | PSP_CTRL_CIRCLE,
};

typedef struct {
    float x, y;
    bool active;
} MetroAim;

void Metro_updateMovement(RunnerKeyboardState* keyboard, unsigned buttons, unsigned previous);
void Metro_updateGameMovement(RunnerKeyboardState* keyboard, unsigned buttons, unsigned previous);
void Metro_updateAim(MetroAim* aim, uint8_t lx, uint8_t ly);
unsigned Metro_stickMovement(uint8_t lx, uint8_t ly);
bool Metro_aimAt(MetroAim* aim, float px, float py, float tx, float ty);

#endif
