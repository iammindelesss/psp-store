/*
 * PSP Store - entry point.
 */
#include <pspkernel.h>

#include "core/app.h"

PSP_MODULE_INFO("PSPSTORE", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);

/* Leave headroom in the user memory partition for the network PRX modules and
   the sceNetInit pool. Without this the default newlib heap claims all free
   memory minus only 512 KB (see libcglue/glue.c), which is not enough to load
   the net modules and their pools: NET_SSL and sceNetInit then fail with
   0x800200D9 / 0x80020190. 4 MB of headroom is ample for those allocations
   while still leaving a large heap for the catalogue and UI. */
PSP_HEAP_THRESHOLD_SIZE_KB(4096);

int main(int argc, char **argv)
{
    return app_run(argc, argv);
}