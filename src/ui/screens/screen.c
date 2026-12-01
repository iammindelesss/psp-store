/*
 * PSP Store - screen registry and shared screen renderer.
 *
 * Screens are data-driven. Each top-level tab maps to a root screen; the
 * Categories and Settings screens own selectable lists whose Cross handler
 * pushes a detail screen. Screens with no real data yet render honest empty
 * states (no invented games, downloads or catalogue entries).
 */
#include <stdio.h>

#include "core/config.h"
#include "core/state.h"
#include "graphics/primitives.h"
#include "graphics/text.h"
#include "ui/components.h"
#include "ui/navigation.h"
#include "ui/screen.h"

/* Real category names (not catalogue entries). */
static const char *const CATEGORIES[] = {
    "Action", "Adventure", "Racing", "Sports", "Simulation", "Strategy",
    "Fighting", "Platformer", "RPG", "Horror", "Puzzle", "Shooter",
    "Emulators", "Utilities", "Other"
};
#define NUM_CATEGORIES ((int)(sizeof(CATEGORIES) / sizeof(CATEGORIES[0])))

/* Real settings entries. */
static const char *const SETTINGS_ITEMS[] = { "About PSP Store", "Themes" };
#define NUM_SETTINGS ((int)(sizeof(SETTINGS_ITEMS) / sizeof(SETTINGS_ITEMS[0])))

/* ---- Cross handlers ---- */
static void act_categories(int sel)
{
    g_app.param = sel;
    nav_push(SCR_CATEGORY);
}

static void act_settings(int sel)
{
    if (sel == 0)
        nav_push(SCR_ABOUT);
    else
        nav_push(SCR_THEME);
}

/* ---- Registry queries ---- */
int screen_item_count(ScreenId id)
{
    switch (id) {
    case SCR_CATEGORIES: return NUM_CATEGORIES;
    case SCR_SETTINGS:   return NUM_SETTINGS;
    default:             return 0;
    }
}

int screen_columns(ScreenId id)
{
    /* All current screens are single-column lists or empty states.
       Grid screens will return their column count here. */
    (void)id;
    return 1;
}

void screen_activate(ScreenId id, int sel)
{
    switch (id) {
    case SCR_CATEGORIES: act_categories(sel); break;
    case SCR_SETTINGS:   act_settings(sel);   break;
    default:                                 break;
    }
}

static const char *hint_for(ScreenId id)
{
    switch (id) {
    case SCR_CATEGORIES:
    case SCR_SETTINGS:
        return "Up/Down Select   X Open   O Back   L/R Tabs";
    case SCR_CATEGORY:
    case SCR_THEME:
    case SCR_ABOUT:
        return "O Back   L/R Tabs";
    default:
        return "L/R Tabs   Start Home";
    }
}

/* ---- Renderer ---- */
void screen_draw(ScreenId id, int sel, int tab)
{
    prim_rect_vgrad(0, 0, SCR_WIDTH, SCR_HEIGHT, COL_BG_TOP, COL_BG_BOTTOM);
    component_nav_bar(tab);

    switch (id) {
    case SCR_LIBRARY:
        component_header("Library");
        component_empty_state("No games yet",
                              "Downloaded games and apps appear here.",
                              "Downloads arrive in a later milestone");
        break;

    case SCR_SEARCH:
        component_header("Search");
        component_empty_state("Search",
                              "Search arrives in a later milestone.",
                              "");
        break;

    case SCR_DOWNLOADS:
        component_header("Downloads");
        component_empty_state("No downloads",
                              "Your download queue appears here.",
                              "Downloads arrive in a later milestone");
        break;

    case SCR_CATEGORIES:
        component_header("Categories");
        component_list(CATEGORIES, NUM_CATEGORIES, sel, g_app.pulse,
                       20, NAV_HEIGHT + 26, SCR_WIDTH - 40, 18, 8);
        break;

    case SCR_CATEGORY: {
        char title[64];
        snprintf(title, sizeof title, "%s", CATEGORIES[g_app.param]);
        component_header(title);
        component_empty_state("Empty category",
                              "No games in this category yet.",
                              "Catalogue browsing arrives later");
        break;
    }

    case SCR_FAVOURITES:
        component_header("Favourites");
        component_empty_state("No favourites",
                              "Favourited games appear here.",
                              "Favourites arrive in a later milestone");
        break;

    case SCR_APPS:
        component_header("Apps");
        component_empty_state("No apps",
                              "Homebrew apps appear here.",
                              "Apps arrive in a later milestone");
        break;

    case SCR_MEDIA:
        component_header("Media");
        component_empty_state("No media",
                              "Screenshots and videos appear here.",
                              "Media arrives in a later milestone");
        break;

    case SCR_SETTINGS:
        component_header("Settings");
        component_list(SETTINGS_ITEMS, NUM_SETTINGS, sel, g_app.pulse,
                       20, NAV_HEIGHT + 26, SCR_WIDTH - 40, 22, 6);
        break;

    case SCR_THEME:
        component_header("Themes");
        component_empty_state("Themes",
                              "Theme selection arrives later.",
                              "");
        break;

    case SCR_ABOUT:
        component_header("About");
        component_about();
        break;

    default:
        break;
    }

    component_hints(hint_for(id));

    if (g_app.status_timer > 0) {
        int w = text_width(g_app.status);
        int x = (SCR_WIDTH - w) / 2;
        if (x < 8)
            x = 8;
        prim_round_rect(x - 8, 232, w + 16, 16, 4, COL_PANEL);
        text_draw(x, 236, COL_ACCENT, g_app.status);
    }
}