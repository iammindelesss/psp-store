/*
 * PSP Store - native text input via the PSP on-screen keyboard (psputility).
 *
 * The keyboard is a system overlay: while it is open the application does not
 * draw, which is the expected PSP behaviour. The call returns as soon as the
 * user confirms or cancels, so the main loop is only paused for the duration
 * of that explicit user action. The PSP OSK uses UTF-16 text; input is treated
 * as Latin (one byte per character).
 */
#include <string.h>

#include <psputility.h>

#include "input/keyboard.h"

#define OSK_BUFFER_MAX 128

static SceUtilityOskData   oskData;
static SceUtilityOskParams oskParams;
static unsigned short      oskIn[OSK_BUFFER_MAX];
static unsigned short      oskOut[OSK_BUFFER_MAX];

int keyboard_open_text(const char *title, char *buf, int bufsz)
{
    int i;
    int confirmed = 0;
    int in_len;
    int desc_len;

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

    /* Build the OSK description from the caller-provided title. */
    static unsigned short oskDesc[OSK_BUFFER_MAX];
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

    oskParams.base.size            = sizeof(pspUtilityDialogCommon);
    oskParams.base.language        = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    oskParams.base.buttonSwap      = PSP_UTILITY_ACCEPT_CROSS;
    oskParams.base.graphicsThread  = 0x11;
    oskParams.base.accessThread    = 0x11;
    oskParams.base.fontThread      = 0x11;
    oskParams.base.soundThread     = 0x11;
    oskParams.base.result          = 0;
    oskParams.datacount            = 1;
    oskParams.data                 = &oskData;

    if (sceUtilityOskInitStart(&oskParams) < 0)
        return 0;

    /* Pump until the keyboard is done (finished or cancelled). */
    for (;;) {
        int st = sceUtilityOskGetStatus();
        if (st == PSP_UTILITY_DIALOG_NONE || st == PSP_UTILITY_DIALOG_FINISHED)
            break;
        sceUtilityOskUpdate(1);
    }

    if (oskData.result == PSP_UTILITY_OSK_RESULT_CHANGED) {
        int n = oskData.outtextlength;
        if (n > bufsz - 1)
            n = bufsz - 1;
        for (i = 0; i < n; i++)
            buf[i] = (char)(oskOut[i] & 0xFF);
        buf[i] = 0;
        confirmed = 1;
    }

    sceUtilityOskShutdownStart();
    while (sceUtilityOskGetStatus() != PSP_UTILITY_DIALOG_NONE)
        sceUtilityOskUpdate(1);

    return confirmed;
}