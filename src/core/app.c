/*
 * PSP Store - application lifecycle.
 *
 * Owns start-up order, the main loop and clean shutdown. The loop is the only
 * place that sequences input -> navigation -> render -> swap.
 */
#include <pspkernel.h>

#include "core/app.h"
#include "core/config.h"
#include "core/state.h"
#include "graphics/graphics.h"
#include "graphics/text.h"
#include "input/controller.h"
#include "ui/navigation.h"
#include "ui/screen.h"

static int exit_cb(int a1, int a2, void *common)
{
    (void)a1;
    (void)a2;
    (void)common;
    g_app.running = 0;
    return 0;
}

static int cb_thread(SceSize args, void *argp)
{
    int cbid;

    (void)args;
    (void)argp;

    cbid = sceKernelCreateCallback("Exit Callback", exit_cb, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void)
{
    int thid = sceKernelCreateThread("update_thread", cb_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0)
        sceKernelStartThread(thid, 0, NULL);
}

int app_run(void)
{
    g_app.running = 1;

    input_init();

    if (graphics_init() < 0)
        return 1;

    text_init();
    navigation_init();
    setup_callbacks();

    while (g_app.running) {
        input_poll();
        navigation_update();

        g_app.pulse = (g_app.pulse + 1) & 255;
        if (g_app.status_timer > 0)
            g_app.status_timer--;

        graphics_begin(COL_BG_BOTTOM);
        screen_draw(nav_current(), nav_selection(), nav_tab());
        graphics_end();
    }

    graphics_term();
    sceKernelExitGame();
    return 0;
}