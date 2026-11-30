/*
 * PSP Store - reusable UI components.
 */
#ifndef PSPSTORE_COMPONENTS_H
#define PSPSTORE_COMPONENTS_H

/* Top navigation bar with the given tab highlighted. */
void component_nav_bar(int selected_tab);

/* Animated selection outline around a tile. */
void component_selection_highlight(int x, int y, int w, int h, int pulse);

/* Bottom hints bar with centred text. */
void component_hints(const char *text);

#endif /* PSPSTORE_COMPONENTS_H */