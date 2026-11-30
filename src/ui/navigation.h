/*
 * PSP Store - UI navigation.
 *
 * Translates controller input into application-state changes. This is the only
 * place that maps buttons to behaviour; screens just read g_app.
 */
#ifndef PSPSTORE_NAVIGATION_H
#define PSPSTORE_NAVIGATION_H

void navigation_init(void);
void navigation_update(void);

#endif /* PSPSTORE_NAVIGATION_H */