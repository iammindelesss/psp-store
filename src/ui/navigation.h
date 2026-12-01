/*
 * PSP Store - UI navigation.
 *
 * Owns the screen stack and translates controller input into navigation:
 * Left/Right (and L/R) switch top-level tabs, Up/Down move the selection,
 * Cross activates, Circle goes back and Start returns to the Library home.
 */
#ifndef PSPSTORE_NAVIGATION_H
#define PSPSTORE_NAVIGATION_H

#include "ui/screen.h"

void     navigation_init(void);
void     navigation_update(void);

ScreenId nav_current(void);
int      nav_selection(void);
int      nav_tab(void);

void     nav_push(ScreenId id);
void     nav_pop(void);
void     nav_set_tab(int tab);
void     nav_home(void);

#endif /* PSPSTORE_NAVIGATION_H */