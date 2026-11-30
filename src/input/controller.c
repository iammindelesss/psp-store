/*
 * PSP Store - controller input implementation.
 */
#include <pspctrl.h>

#include "input/controller.h"

InputState g_input;

static unsigned int prev_buttons;
static int rep[4];

static const unsigned int dmask[4] = {
    PSP_CTRL_UP, PSP_CTRL_DOWN, PSP_CTRL_LEFT, PSP_CTRL_RIGHT
};

void input_init(void)
{
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);
    prev_buttons = 0;
    g_input.held = 0;
    g_input.pressed = 0;
    g_input.repeat = 0;
    rep[0] = rep[1] = rep[2] = rep[3] = 0;
}

void input_poll(void)
{
    SceCtrlData pad;
    unsigned int now;
    int i;

    sceCtrlPeekBufferPositive(&pad, 1);
    now = pad.Buttons;

    g_input.held = now;
    g_input.pressed = now & ~prev_buttons;
    prev_buttons = now;

    g_input.repeat = 0;
    for (i = 0; i < 4; i++) {
        if (now & dmask[i]) {
            rep[i]++;
            /* Initial delay, then repeat every 5 frames. */
            if (rep[i] > 20 && (rep[i] % 5) == 0)
                g_input.repeat |= dmask[i];
        } else {
            rep[i] = 0;
        }
    }
}