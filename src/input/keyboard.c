/*
 * PSP Store - native text input via the PSP on-screen keyboard (psputility).
 *
 * The keyboard is a system overlay: while it is open the application does not
 * draw, which is the expected PSP behaviour. The call returns as soon as the
 * user confirms or cancels, so the main loop is only paused for the duration
 * of that explicit user action. The PSP OSK uses UTF-16 text; input is treated
 * as Latin (one byte per character).
 *
 * Lifecycle (per PSPSDK utility dialog requirements):
 *   1. Load the utility module (sceUtilityLoadModule).
 *   2. Zero and populate SceUtilityOskParams + SceUtilityOskData.
 *   3. base.size MUST be sizeof(SceUtilityOskParams).
 *   4. sceUtilityOskInitStart() launches the dialog.
 *   5. Poll sceUtilityOskGetStatus() + sceUtilityOskUpdate(1) + VBlank wait
 *      until done. The VBlank wait paces the OSK's graphics thread and is
 *      required for the OSK to make progress (removing it freezes the PSP).
 *   6. sceUtilityOskShutdownStart() + poll until status is NONE.
 *   7. Unload the utility module.
 *
 * A safety timeout prevents an infinite polling loop if the OSK never
 * reaches a terminal state.
 *
 * Every lifecycle step and return code is logged to net.log for diagnostics.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <pspdisplay.h>
#include <psputility.h>
#include <psputility_modules.h>

#ifndef PSP_MODULE_UTILITY
#define PSP_MODULE_UTILITY 0x100
#endif

#include "core/state.h"
#include "input/keyboard.h"

#define OSK_BUFFER_MAX 128
#define OSK_POLL_MAX_FRAMES 1200   /* ~20s at 60fps, generous upper bound */

static SceUtilityOskData   oskData;
static SceUtilityOskParams oskParams;
static unsigned short      oskIn[OSK_BUFFER_MAX];
static unsigned short      oskOut[OSK_BUFFER_MAX];
static unsigned short      oskDesc[OSK_BUFFER_MAX];

/* Append an OSK diagnostic line to net.log. */
static void osk_diag(const char *fmt, ...)
{
    char path[300];
    char line[192];
    va_list ap;
    FILE *f;

    snprintf(path, sizeof path, "%s/net.log", g_base_dir);
    f = fopen(path, "a");
    if (!f)
        return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(f, "[osk] %s\n", line);
    fclose(f);
}

int keyboard_open_text(const char *title, char *buf, int bufsz)
{
    int i;
    int confirmed = 0;
    int in_len;
    int desc_len;
    int st;
    int r;
    int n;
    int frames;

    if (!buf || bufsz <= 0)
        return 0;

    /* Preserve existing text as initial OSK content (e.g. a saved IP). */
    in_len = (int)strlen(buf);
    if (in_len > OSK_BUFFER_MAX - 1)
        in_len = OSK_BUFFER_MAX - 1;
    for (i = 0; i < in_len; i++)
        oskIn[i] = (unsigned short)(unsigned char)buf[i];
    oskIn[in_len] = 0;
    buf[0] = 0;

    memset(&oskData, 0, sizeof oskData);
    memset(&oskParams, 0, sizeof oskParams);
    memset(oskOut, 0, sizeof oskOut);

    /* Load the utility module required by the OSK dialog. */
    r = sceUtilityLoadModule(PSP_MODULE_UTILITY);
    osk_diag("sceUtilityLoadModule(UTILITY) -> %d", r);

    /* Build the OSK description from the caller-provided title. */
    desc_len = (int)strlen(title ? title : "");
    if (desc_len > OSK_BUFFER_MAX - 1)
        desc_len = OSK_BUFFER_MAX - 1;
    for (i = 0; i < desc_len; i++)
        oskDesc[i] = (unsigned short)(unsigned char)(title ? title[i] : ' ');
    oskDesc[desc_len] = 0;

    oskData.language      = PSP_UTILITY_OSK_LANGUAGE_ENGLISH;
    oskData.inputtype     = PSP_UTILITY_OSK_INPUTTYPE_ALL;
    oskData.lines         = 1;
    oskData.desc          = oskDesc;
    oskData.intext        = oskIn;
    oskData.outtextlength = 0;
    oskData.outtext       = oskOut;
    oskData.outtextlimit  = OSK_BUFFER_MAX - 1;
    oskData.result        = PSP_UTILITY_OSK_RESULT_UNCHANGED;

    oskParams.base.size            = sizeof(SceUtilityOskParams);
    oskParams.base.language        = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    oskParams.base.buttonSwap      = PSP_UTILITY_ACCEPT_CROSS;
    oskParams.base.graphicsThread  = 0x11;
    oskParams.base.accessThread    = 0x11;
    oskParams.base.fontThread      = 0x11;
    oskParams.base.soundThread     = 0x11;
    oskParams.base.result          = 0;
    oskParams.datacount            = 1;
    oskParams.data                 = &oskData;

    osk_diag("oskParams.base.size=%u (expected %u)",
             (unsigned)oskParams.base.size,
             (unsigned)sizeof(SceUtilityOskParams));

    /* Start the OSK dialog. */
    r = sceUtilityOskInitStart(&oskParams);
    osk_diag("sceUtilityOskInitStart -> %d", r);
    if (r < 0) {
        sceUtilityUnloadModule(PSP_MODULE_UTILITY);
        return 0;
    }

    /* Pump until the keyboard is done (finished or cancelled).
       The VBlank wait paces the OSK's graphics thread. Without it the
       OSK never advances and the PSP freezes. */
    frames = 0;
    for (;;) {
        st = sceUtilityOskGetStatus();
        osk_diag("sceUtilityOskGetStatus -> %d", st);
        if (st == PSP_UTILITY_DIALOG_NONE || st == PSP_UTILITY_DIALOG_FINISHED)
            break;
        if (++frames > OSK_POLL_MAX_FRAMES) {
            osk_diag("poll timeout after %d frames, forcing shutdown", frames);
            break;
        }
        sceUtilityOskUpdate(1);
        sceDisplayWaitVblankStart();
    }

    if (oskData.result == PSP_UTILITY_OSK_RESULT_CHANGED) {
        n = oskData.outtextlength;
        if (n > bufsz - 1)
            n = bufsz - 1;
        for (i = 0; i < n; i++)
            buf[i] = (char)(oskOut[i] & 0xFF);
        buf[i] = 0;
        confirmed = 1;
    }
    osk_diag("oskData.result -> %d confirmed=%d",
             (int)oskData.result, confirmed);

    /* Shut down the OSK dialog. */
    r = sceUtilityOskShutdownStart();
    osk_diag("sceUtilityOskShutdownStart -> %d", r);
    frames = 0;
    while ((st = sceUtilityOskGetStatus()) != PSP_UTILITY_DIALOG_NONE) {
        osk_diag("shutdown: sceUtilityOskGetStatus -> %d", st);
        if (++frames > OSK_POLL_MAX_FRAMES) {
            osk_diag("shutdown timeout after %d frames", frames);
            break;
        }
        sceUtilityOskUpdate(1);
        sceDisplayWaitVblankStart();
    }

    /* Re-sync our display with the system after the OSK releases it. */
    sceDisplayWaitVblankStart();

    sceUtilityUnloadModule(PSP_MODULE_UTILITY);
    osk_diag("sceUtilityUnloadModule done");

    return confirmed;
}
