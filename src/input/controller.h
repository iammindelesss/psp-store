/*
 * PSP Store - controller input.
 *
 * One poll per frame fills g_input with the held buttons, rising-edge presses
 * and D-pad auto-repeat pulses. The rest of the application reads g_input
 * instead of touching sceCtrl directly.
 */
#ifndef PSPSTORE_CONTROLLER_H
#define PSPSTORE_CONTROLLER_H

typedef struct {
    unsigned int held;     /* buttons currently down */
    unsigned int pressed;  /* buttons that went down this frame */
    unsigned int repeat;   /* D-pad auto-repeat pulses this frame */
} InputState;

extern InputState g_input;

void input_init(void);
void input_poll(void);

#endif /* PSPSTORE_CONTROLLER_H */