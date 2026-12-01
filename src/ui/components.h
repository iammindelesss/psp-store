/*
 * PSP Store - reusable UI components.
 */
#ifndef PSPSTORE_COMPONENTS_H
#define PSPSTORE_COMPONENTS_H

/* Two-row top navigation bar with the given tab highlighted. */
void component_nav_bar(int selected_tab);

/* Content header (title + accent underline) below the nav bar. */
void component_header(const char *title);

/* Centred empty-state panel with a title, message and optional hint. */
void component_empty_state(const char *title, const char *msg, const char *hint);

/* Scrollable list of selectable rows with the given index highlighted. */
void component_list(const char *const *items, int count, int sel, int pulse,
                    int x, int y, int w, int row_h, int max_rows);

/* Title provider for component_list_source: return the string for a row. */
typedef const char *(*ComponentTitleFn)(int index, void *ctx);

/* Scrollable list backed by a title callback. Only visible rows are
   materialised, so the list can span a dataset far larger than RAM. */
void component_list_source(ComponentTitleFn fn, void *ctx, int count, int sel,
                           int pulse, int x, int y, int w, int row_h,
                           int max_rows);

/* Animated selection outline around a rectangle. */
void component_selection_highlight(int x, int y, int w, int h, int pulse);

/* Bottom hints bar with centred text. */
void component_hints(const char *text);

/* About screen content. */
void component_about(void);

#endif /* PSPSTORE_COMPONENTS_H */