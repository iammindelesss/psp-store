/*
 * PSP Store - UI navigation implementation.
 *
 * The screen stack lives here. The top-level tab (g_app.tab) is always the
 * root of the stack, so the navigation bar keeps highlighting the owning tab
 * even while a detail screen is open.
 */
#include <pspctrl.h>

#include "core/config.h"
#include "core/state.h"
#include "input/controller.h"
#include "ui/navigation.h"
#include "ui/screen.h"

#define STACK_MAX 32

static ScreenId g_stack[STACK_MAX];
static int g_depth;

/* Root screen for each top-level tab. */
static ScreenId root_screen_for_tab(int tab)
{
    switch (tab) {
    case TAB_LIBRARY:    return SCR_LIBRARY;
    case TAB_SEARCH:     return SCR_SEARCH;
    case TAB_DOWNLOADS:  return SCR_DOWNLOADS;
    case TAB_CATEGORIES: return SCR_CATEGORIES;
    case TAB_FAVOURITES: return SCR_FAVOURITES;
    case TAB_APPS:       return SCR_APPS;
    case TAB_MEDIA:      return SCR_MEDIA;
    case TAB_SETTINGS:   return SCR_SETTINGS;
    default:             return SCR_LIBRARY;
    }
}

void nav_push(ScreenId id)
{
    if (g_depth < STACK_MAX)
        g_stack[g_depth++] = id;
    g_app.sel = 0;
    screen_invalidate();
}

void nav_pop(void)
{
    if (g_depth > 1) {
        g_depth--;
        g_app.sel = 0;
        screen_invalidate();
    }
}

void nav_set_tab(int tab)
{
    g_app.tab = tab;
    g_depth = 0;
    g_stack[g_depth++] = root_screen_for_tab(tab);
    g_app.sel = 0;
    screen_invalidate();
}

void nav_home(void)
{
    nav_set_tab(TAB_LIBRARY);
}

ScreenId nav_current(void)
{
    return g_stack[g_depth - 1];
}

int nav_selection(void)
{
    return g_app.sel;
}

int nav_tab(void)
{
    return g_app.tab;
}

void navigation_init(void)
{
    g_app.tab = TAB_LIBRARY;
    g_app.sel = 0;
    g_app.param = 0;
    g_app.pulse = 0;
    g_app.status[0] = 0;
    g_app.status_timer = 0;
    g_app.search_query[0] = 0;
    g_depth = 0;
    nav_set_tab(TAB_LIBRARY);
}

void navigation_update(void)
{
    unsigned int p = g_input.pressed;
    unsigned int move = g_input.pressed | g_input.repeat;
    int count;
    int cols;

    /* L/R triggers switch top-level tabs. D-pad Left/Right never do. */
    if (p & PSP_CTRL_RTRIGGER) nav_set_tab((g_app.tab + 1) % TAB_COUNT);
    if (p & PSP_CTRL_LTRIGGER) nav_set_tab((g_app.tab + TAB_COUNT - 1) % TAB_COUNT);

    /* Start returns to the Library home screen. */
    if (p & PSP_CTRL_START)
        nav_home();

    /* D-pad moves the selection within the current screen. */
    count = screen_item_count(nav_current());
    if (count > 0) {
        /* Keep the selection in bounds if the item count changed. */
        if (g_app.sel >= count)
            g_app.sel = count - 1;
        if (g_app.sel < 0)
            g_app.sel = 0;
        cols = screen_columns(nav_current());
        if (cols <= 1) {
            /* List layout: Up/Down move through entries; Left/Right do nothing. */
            if (move & PSP_CTRL_DOWN)
                g_app.sel = (g_app.sel + 1) % count;
            if (move & PSP_CTRL_UP)
                g_app.sel = (g_app.sel + count - 1) % count;
        } else {
            /* Grid layout: Left/Right horizontal, Up/Down vertical (clamped). */
            if (move & PSP_CTRL_RIGHT)
                g_app.sel = (g_app.sel + 1 < count) ? g_app.sel + 1 : g_app.sel;
            if (move & PSP_CTRL_LEFT)
                g_app.sel = (g_app.sel - 1 >= 0) ? g_app.sel - 1 : g_app.sel;
            if (move & PSP_CTRL_DOWN)
                g_app.sel = (g_app.sel + cols < count) ? g_app.sel + cols : g_app.sel;
            if (move & PSP_CTRL_UP)
                g_app.sel = (g_app.sel - cols >= 0) ? g_app.sel - cols : g_app.sel;
        }
    }

    /* Cross activates the selected item. */
    if (p & PSP_CTRL_CROSS)
        screen_activate(nav_current(), g_app.sel);

    /* Circle goes back. */
    if (p & PSP_CTRL_CIRCLE)
        nav_pop();
}