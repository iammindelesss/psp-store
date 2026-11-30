/*
 * PSP Store - entry point.
 */
#include <pspkernel.h>

#include "core/app.h"

PSP_MODULE_INFO("PSPSTORE", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return app_run();
}