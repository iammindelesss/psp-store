/*
 * PSP Store - screen registry interface.
 *
 * A ScreenId identifies a concrete screen. Screens are data-driven: the
 * registry supplies a title, an optional list of selectable items and an
 * activate handler; the shared renderer draws empty / list / custom screens.
 */
#ifndef PSPSTORE_SCREEN_H
#define PSPSTORE_SCREEN_H

typedef enum {
    SCR_LIBRARY = 0,
    SCR_SEARCH,
    SCR_DOWNLOADS,
    SCR_CATEGORIES,
    SCR_CATEGORY,   /* a single category (param = category index) */
    SCR_FAVOURITES,
    SCR_APPS,
    SCR_MEDIA,
    SCR_SETTINGS,
    SCR_THEME,
    SCR_ABOUT,
    SCR_ENTRY,      /* a single catalogue entry (param = catalogue index) */
    SCR_COUNT
} ScreenId;

/* Number of selectable items on a screen (0 = empty screen). */
int  screen_item_count(ScreenId id);

/* Column count for grid layouts (1 = single-column list). */
int  screen_columns(ScreenId id);

/* Handle Cross on the given screen with the given selected index. */
void screen_activate(ScreenId id, int sel);

/* Drop any cached search/filter results (call after catalogue changes). */
void screen_invalidate(void);

/* Render the screen (background, nav bar, content, hints, status). */
void screen_draw(ScreenId id, int sel, int tab);

#endif /* PSPSTORE_SCREEN_H */