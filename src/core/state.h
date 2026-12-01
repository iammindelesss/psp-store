/*
 * PSP Store - global application state.
 */
#ifndef PSPSTORE_STATE_H
#define PSPSTORE_STATE_H

/* Top-level navigation tabs, in display order. */
typedef enum {
    TAB_LIBRARY = 0,
    TAB_SEARCH,
    TAB_DOWNLOADS,
    TAB_CATEGORIES,
    TAB_FAVOURITES,
    TAB_APPS,
    TAB_MEDIA,
    TAB_SETTINGS,
    TAB_COUNT
} TabId;

typedef struct {
    int  running;       /* main loop flag, cleared by the exit callback */
    int  tab;           /* active top-level tab (TabId), drives the nav bar */
    int  sel;           /* selected item index within the current screen */
    int  param;         /* generic screen parameter (e.g. chosen category) */
    int  pulse;         /* free-running animation phase (0..255) */
    char status[64];    /* transient status line */
    int  status_timer;  /* frames the status line remains visible */
    char search_query[64]; /* current search text (empty until a keyboard exists) */
} AppState;

extern AppState g_app;

/* Directory the EBOOT was launched from (ends with a separator). */
extern char g_base_dir[256];

/* Set the transient status line (printf-style). */
void state_set_status(const char *fmt, ...);

#endif /* PSPSTORE_STATE_H */