/*
 * PSP Store - global application state.
 */
#include <stdarg.h>
#include <stdio.h>

#include "core/state.h"

AppState g_app;

/* Directory the EBOOT was launched from; updated from argv[0] at start-up. */
char g_base_dir[256] = "ms0:/PSP/GAME/PSPSTORE/";

void state_set_status(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(g_app.status, sizeof g_app.status, fmt, ap);
    va_end(ap);

    g_app.status_timer = 120;
}