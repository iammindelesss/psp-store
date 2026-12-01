/*
 * PSP Store - application lifecycle.
 *
 * Owns start-up order, the main loop and clean shutdown. The loop is the only
 * place that sequences input -> navigation -> render -> swap.
 */
#include <stdio.h>
#include <string.h>

#include <pspkernel.h>

#include "catalogue/catalogue.h"
#include "catalogue/catalogue_storage.h"
#include "core/app.h"
#include "core/config.h"
#include "core/state.h"
#include "graphics/graphics.h"
#include "graphics/text.h"
#include "input/controller.h"
#include "network/network.h"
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

/* Derive the launch directory (ends with a separator) from argv[0]. */
static void derive_base_dir(const char *argv0)
{
    const char *slash;

    if (!argv0 || argv0[0] == 0)
        return;

    slash = strrchr(argv0, '/');
    if (!slash)
        return;

    {
        size_t len = (size_t)(slash - argv0) + 1;   /* include the '/' */
        if (len >= sizeof g_base_dir)
            len = sizeof g_base_dir - 1;
        memcpy(g_base_dir, argv0, len);
        g_base_dir[len] = 0;
    }
}

int app_run(int argc, char **argv)
{
    g_app.running = 1;

    if (argc > 0)
        derive_base_dir(argv[0]);

    input_init();

    if (graphics_init() < 0)
        return 1;

    text_init();

    catalogue_init();
    catalogue_load(g_base_dir);

    /* Networking is optional: a missing network never blocks start-up. The
       catalogue is already available from disk for offline use. */
    network_init();

    navigation_init();
    setup_callbacks();

    {
        int last_count = catalogue_count();

        while (g_app.running) {
            input_poll();
            navigation_update();
            network_poll();

            /* A refresh performed by the worker adds entries; drop cached
               search/filter results so the UI reflects the new catalogue. */
            if (catalogue_count() != last_count) {
                last_count = catalogue_count();
                screen_invalidate();
            }

            g_app.pulse = (g_app.pulse + 1) & 255;
            if (g_app.status_timer > 0)
                g_app.status_timer--;

            graphics_begin(COL_BG_BOTTOM);
            screen_draw(nav_current(), nav_selection(), nav_tab());
            graphics_end();
        }
    }

    network_shutdown();
    catalogue_save(g_base_dir);
    catalogue_shutdown();
    graphics_term();
    sceKernelExitGame();
    return 0;
}