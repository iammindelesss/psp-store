/*
 * PSP Store - screen registry and shared screen renderer.
 *
 * Screens are data-driven. Each top-level tab maps to a root screen; the
 * Categories and Settings screens own selectable lists whose Cross handler
 * pushes a detail screen. Library, Search and Categories are backed by the
 * real catalogue data layer (no invented entries): an empty catalogue renders
 * an honest empty state, and populated screens list real entries.
 */
#include <stdio.h>

#include "catalogue/catalogue.h"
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

/* Scratch buffers for the list currently being rendered/navigated.
   g_titles[i] points at the title of the catalogue entry shown in slot i;
   g_indices[i] is that entry's catalogue index. */
static const char *g_titles[CAT_MAX_ENTRIES];
static int         g_indices[CAT_MAX_ENTRIES];
static int         g_list_count;

/* Rebuild the list for Library / Search / Category screens. */
static void build_list(ScreenId id)
{
    int i, n = 0;

    g_list_count = 0;

    switch (id) {
    case SCR_LIBRARY:
        for (i = 0; i < catalogue_count() && n < CAT_MAX_ENTRIES; i++) {
            CatEntry *e = catalogue_get(i);
            if (!e)
                continue;
            g_indices[n] = i;
            g_titles[n] = e->title;
            n++;
        }
        break;

    case SCR_SEARCH:
        n = catalogue_search(g_app.search_query, g_indices, CAT_MAX_ENTRIES);
        for (i = 0; i < n; i++) {
            CatEntry *e = catalogue_get(g_indices[i]);
            g_titles[i] = e ? e->title : "";
        }
        break;

    case SCR_CATEGORY:
        n = catalogue_filter_category(CATEGORIES[g_app.param],
                                      g_indices, CAT_MAX_ENTRIES);
        for (i = 0; i < n; i++) {
            CatEntry *e = catalogue_get(g_indices[i]);
            g_titles[i] = e ? e->title : "";
        }
        break;

    default:
        break;
    }

    g_list_count = n;
}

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

/* Open the detail screen for the entry in the given list slot. */
static void act_entry(int sel)
{
    if (sel < 0 || sel >= g_list_count)
        return;
    g_app.param = g_indices[sel];
    nav_push(SCR_ENTRY);
}

/* ---- Registry queries ---- */
int screen_item_count(ScreenId id)
{
    switch (id) {
    case SCR_LIBRARY:
    case SCR_SEARCH:
    case SCR_CATEGORY:
        build_list(id);
        return g_list_count;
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
    case SCR_LIBRARY:
    case SCR_SEARCH:
    case SCR_CATEGORY:   build_list(id); act_entry(sel); break;
    default:                                 break;
    }
}

static const char *hint_for(ScreenId id)
{
    switch (id) {
    case SCR_CATEGORIES:
    case SCR_SETTINGS:
        return "Up/Down Select   X Open   O Back   L/R Tabs";
    case SCR_LIBRARY:
    case SCR_SEARCH:
    case SCR_CATEGORY:
        return "Up/Down Select   X Open   O Back   L/R Tabs";
    case SCR_ENTRY:
    case SCR_THEME:
    case SCR_ABOUT:
        return "O Back   L/R Tabs";
    default:
        return "L/R Tabs   Start Home";
    }
}

/* ---- Entry detail renderer ---- */
static void draw_entry(int index)
{
    CatEntry *e = catalogue_get(index);
    char line[96];
    int x = 24;
    int y = NAV_HEIGHT + 24;
    int w = SCR_WIDTH - 48;
    int h = SCR_HEIGHT - NAV_HEIGHT - HINTS_HEIGHT - 34;

    prim_round_rect(x, y, w, h, 8, COL_PANEL);
    prim_rect(x, y, 4, h, COL_ACCENT);

    if (!e) {
        component_empty_state("Entry unavailable",
                              "This catalogue entry could not be loaded.", "");
        return;
    }

    {
        int ty = y + 14;
        int tw = text_width(e->title);
        if (tw > w - 24)
            tw = w - 24;
        text_draw(x + 16, ty, COL_TEXT, e->title);
        prim_rect(x + 16, ty + 11, tw, 2, COL_ACCENT);
    }

    y += 34;

    snprintf(line, sizeof line, "By %s", e->developer[0] ? e->developer : "Unknown");
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    snprintf(line, sizeof line, "Version %s", e->version[0] ? e->version : "-");
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    snprintf(line, sizeof line, "Category: %s",
             e->category[0] ? e->category : "Uncategorised");
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    snprintf(line, sizeof line, "Type: %s", catalogue_type_name(e->type));
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    if (e->size > 0) {
        snprintf(line, sizeof line, "Size: %u KB", e->size / 1024u);
        text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;
    }

    {
        const char *flags = e->installed ? "Installed" : "Not installed";
        if (e->favourite)
            snprintf(line, sizeof line, "%s  |  Favourite", flags);
        else
            snprintf(line, sizeof line, "%s", flags);
        text_draw(x + 16, y, COL_ACCENT, line);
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
        build_list(id);
        if (g_list_count > 0)
            component_list(g_titles, g_list_count, sel, g_app.pulse,
                           20, NAV_HEIGHT + 26, SCR_WIDTH - 40, 18, 8);
        else
            component_empty_state("No entries yet",
                                  "Your catalogue is empty.",
                                  "Homebrew entries appear here once added");
        break;

    case SCR_SEARCH:
        component_header("Search");
        build_list(id);
        if (g_list_count > 0)
            component_list(g_titles, g_list_count, sel, g_app.pulse,
                           20, NAV_HEIGHT + 26, SCR_WIDTH - 40, 18, 8);
        else if (g_app.search_query[0] == 0)
            component_empty_state("Search",
                                  "Search the catalogue by title or description.",
                                  "");
        else
            component_empty_state("No results",
                                  "Nothing matched your search.",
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
        build_list(id);
        if (g_list_count > 0)
            component_list(g_titles, g_list_count, sel, g_app.pulse,
                           20, NAV_HEIGHT + 26, SCR_WIDTH - 40, 18, 8);
        else
            component_empty_state("Empty category",
                                  "No entries in this category yet.",
                                  "");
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

    case SCR_ENTRY: {
        char title[64];
        CatEntry *e = catalogue_get(g_app.param);
        snprintf(title, sizeof title, "%s",
                 (e && e->title[0]) ? e->title : "Details");
        component_header(title);
        draw_entry(g_app.param);
        break;
    }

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