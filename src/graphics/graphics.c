/*
 * PSP Store - GU graphics core implementation.
 *
 * Initialisation sequence and per-frame loop are modelled on the official
 * PSPSDK GU samples (src/samples/gu/font, src/samples/gu/sprite):
 *   - sceGuInit() first, then guGetStaticVramBuffer() for VRAM buffers.
 *   - 32-bit (GU_PSM_8888) double colour buffer + 16-bit depth buffer.
 *   - 2D: GU_TRANSFORM_2D, scissor to the visible screen, no depth test.
 *   - Per frame: Start -> Clear -> draw -> Finish -> Sync -> vblank -> Swap.
 */
#include <pspgu.h>
#include <pspdisplay.h>

#include "core/config.h"
#include "graphics/graphics.h"

/* Display list: 16-byte aligned, reused every frame. */
static unsigned int __attribute__((aligned(16))) list[262144];

static void *fbp0;   /* draw buffer A */
static void *fbp1;   /* draw buffer B (display) */
static void *zbp;    /* depth buffer */

int graphics_init(void)
{
    if (sceGuInit() < 0)
        return -1;

    /* Allocate the two colour buffers and one depth buffer from VRAM. */
    fbp0 = guGetStaticVramBuffer(BUF_WIDTH, SCR_HEIGHT, GU_PSM_8888);
    fbp1 = guGetStaticVramBuffer(BUF_WIDTH, SCR_HEIGHT, GU_PSM_8888);
    zbp  = guGetStaticVramBuffer(BUF_WIDTH, SCR_HEIGHT, GU_PSM_4444);

    sceGuStart(GU_DIRECT, list);
    sceGuDrawBuffer(GU_PSM_8888, fbp0, BUF_WIDTH);
    sceGuDispBuffer(SCR_WIDTH, SCR_HEIGHT, fbp1, BUF_WIDTH);
    sceGuDepthBuffer(zbp, BUF_WIDTH);

    /* Centre the 480x272 viewport inside the 4096x4096 GU space. */
    sceGuOffset(2048 - (SCR_WIDTH / 2), 2048 - (SCR_HEIGHT / 2));
    sceGuViewport(2048, 2048, SCR_WIDTH, SCR_HEIGHT);

    /* 2D UI: clip to the screen, no depth, alpha blending for text. */
    sceGuScissor(0, 0, SCR_WIDTH, SCR_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_CULL_FACE);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuShadeModel(GU_SMOOTH);

    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);

    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
    return 0;
}

void graphics_term(void)
{
    sceGuTerm();
}

void graphics_begin(unsigned int clear_color)
{
    sceGuStart(GU_DIRECT, list);
    sceGuClearColor(clear_color);
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
}

void graphics_end(void)
{
    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
}