/*
 * PSP Store - UI navigation implementation (Milestone 1).
 *
 * L/R switch top-level tabs, the D-pad (with auto-repeat) moves the content
 * selection, Cross gives honest feedback about the current selection, and
 * Circle/Start/Triangle/Square are reserved for later milestones.
 */
#include <pspctrl.h>

#include "core/config.h"
#include "core/state.h"
#include "input/controller.h"
#include "ui/navigation.h"

void navigation_init(void)
{
    g_app.tab = TAB_HOME;
    g_app.sel = 0;
    g_app.pulse = 0;
    g_app.status[0] = 0;
    g_app.status_timer = 0;
}

void navigation_update(void)
{
    unsigned int p = g_input.pressed;
    unsigned int move = g_input.pressed | g_input.repeat;

    /* Tab switching. */
    if (p & PSP_CTRL_RTRIGGER) {
        g_app.tab = (g_app.tab + 1) % TAB_COUNT;
        g_app.sel = 0;
    }
    if (p & PSP_CTRL_LTRIGGER) {
        g_app.tab = (g_app.tab + TAB_COUNT - 1) % TAB_COUNT;
        g_app.sel = 0;
    }

    /* Content selection (single row of tiles, wraps). */
    if (move & PSP_CTRL_RIGHT)
        g_app.sel = (g_app.sel + 1) % NUM_TILES;
    if (move & PSP_CTRL_LEFT)
        g_app.sel = (g_app.sel + NUM_TILES - 1) % NUM_TILES;
    if (move & PSP_CTRL_DOWN)
        g_app.sel = (g_app.sel + 1) % NUM_TILES;
    if (move & PSP_CTRL_UP)
        g_app.sel = (g_app.sel + NUM_TILES - 1) % NUM_TILES;

    /* Cross: report the current selection (content arrives in a later milestone). */
    if (p & PSP_CTRL_CROSS)
        state_set_status("Selected item %d", g_app.sel + 1);

    /* Circle (back), Start, Triangle and Square are reserved for later use. */
}