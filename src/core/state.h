/*
 * PSP Store - global application state.
 */
#ifndef PSPSTORE_STATE_H
#define PSPSTORE_STATE_H

typedef enum {
    TAB_HOME = 0,
    TAB_GAMES,
    TAB_APPS,
    TAB_SETTINGS,
    TAB_COUNT
} TabId;

typedef struct {
    int  running;       /* main loop flag, cleared by the exit callback */
    int  tab;           /* selected top navigation tab (TabId) */
    int  sel;           /* selected content tile index */
    int  pulse;         /* free-running animation phase (0..255) */
    char status[64];    /* transient status line */
    int  status_timer;  /* frames the status line remains visible */
} AppState;

extern AppState g_app;

/* Set the transient status line (printf-style). */
void state_set_status(const char *fmt, ...);

#endif /* PSPSTORE_STATE_H */