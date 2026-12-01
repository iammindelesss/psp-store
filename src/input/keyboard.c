/*
 * PSP Store - native text input via the PSP on-screen keyboard (psputility).
 *
 * The keyboard is a system overlay: while it is open the application does not
 * draw, which is the expected PSP behaviour. The call returns as soon as the
 * user confirms or cancels, so the main loop is only paused for the duration
 * of that explicit user action.
 */
#include <string.h>

#include <psputility.h>

#include "input/keyboard.h"

#define OSK_BUFFER_MAX 128

static PspUtilityOskData   oskData;
static PspUtilityOskParams oskParams;
static char                oskBuffer[OSK_BUFFER_MAX];

int keyboard_open_text(const char *title, char *buf, int bufsz)
{
    int status;
    int confirmed = 0;

    if (!buf || bufsz <= 0)
        return 0;
    buf[0] = 0;

    (void)title;   /* the native keyboard has no title field in this SDK */

    memset(&oskData, 0, sizeof oskData);
    memset(&oskParams, 0, sizeof oskParams);
    memset(oskBuffer, 0, sizeof oskBuffer);

    oskData.language  = PSP_UTILITY_OSK_LANGUAGE_ENGLISH;
    oskData.filespl   = 0;
    oskData.inputtype = PSP_UTILITY_OSK_INPUTTYPE_DEFAULT;
    oskData.length    = OSK_BUFFER_MAX;
    oskData.text      = oskBuffer;

    oskParams.base.uiLanguage            = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    oskParams.base.buttonSwap            = PSP_UTILITY_SCREEN_BUTTONSWAP_NO;
    oskParams.base.renderThreadPriority  = 0x11;
    oskParams.base.renderThreadStackSize = 0x1000;
    oskParams.base.pspThreadPriority     = 0x11;
    oskParams.base.pspThreadStackSize    = 0x1000;
    oskParams.base.unused                = 0;
    oskParams.inputData                  = &oskData;

    if (sceUtilityOskInit(&oskParams.base) < 0)
        return 0;

    while ((status = sceUtilityOskGetStatus(&oskParams.base)) == PSP_UTILITY_OSK_RUNNING)
        sceUtilityOskUpdate(&oskParams.base);

    if (status == PSP_UTILITY_OSK_FINISHED && oskData.result == 0) {
        int n = (int)strlen(oskBuffer);
        if (n > bufsz - 1)
            n = bufsz - 1;
        memcpy(buf, oskBuffer, (size_t)n);
        buf[n] = 0;
        confirmed = 1;
    }

    sceUtilityOskShutdown(&oskParams.base);
    return confirmed;
}