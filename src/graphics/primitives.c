/*
 * PSP Store - 2D drawing primitives.
 *
 * Solid geometry uses GU_SPRITES with per-vertex 8888 colour and 16-bit 2D
 * positions (GU_TRANSFORM_2D coordinates are screen pixels). Gradients are
 * drawn as 1-pixel horizontal strips so the result is a guaranteed vertical
 * blend regardless of sprite interpolation rules.
 */
#include <pspgu.h>

#include "core/config.h"
#include "graphics/primitives.h"

typedef struct {
    unsigned int color;
    short x, y, z, pad;
} PVertex;

/* Draw a solid sprite without touching texture state (caller manages it). */
static void fill_rect(int x, int y, int w, int h, unsigned int color)
{
    PVertex *v = (PVertex *)sceGuGetMemory(sizeof(PVertex) * 2);

    v[0].color = color;
    v[0].x = (short)x;
    v[0].y = (short)y;
    v[0].z = 0;
    v[0].pad = 0;

    v[1].color = color;
    v[1].x = (short)(x + w);
    v[1].y = (short)(y + h);
    v[1].z = 0;
    v[1].pad = 0;

    sceGuDrawArray(GU_SPRITES,
                   GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                   2, NULL, v);
}

unsigned int color_mix(unsigned int a, unsigned int b, int t)
{
    int ar = (int)(a & 255), ag = (int)((a >> 8) & 255), ab = (int)((a >> 16) & 255);
    int br = (int)(b & 255), bg = (int)((b >> 8) & 255), bb = (int)((b >> 16) & 255);
    int r  = (ar * (255 - t) + br * t) / 255;
    int g  = (ag * (255 - t) + bg * t) / 255;
    int bl = (ab * (255 - t) + bb * t) / 255;

    return 0xFF000000u | ((unsigned int)bl << 16) | ((unsigned int)g << 8) | (unsigned int)r;
}

void prim_rect(int x, int y, int w, int h, unsigned int color)
{
    sceGuDisable(GU_TEXTURE_2D);
    fill_rect(x, y, w, h, color);
}

void prim_rect_vgrad(int x, int y, int w, int h, unsigned int top, unsigned int bottom)
{
    int i;

    sceGuDisable(GU_TEXTURE_2D);
    if (h <= 0)
        return;
    for (i = 0; i < h; i++) {
        int t = (h > 1) ? (i * 255) / (h - 1) : 0;
        fill_rect(x, y + i, w, 1, color_mix(top, bottom, t));
    }
}

void prim_round_rect(int x, int y, int w, int h, int r, unsigned int color)
{
    if (r < 0)
        r = 0;
    if (r * 2 > w)
        r = w / 2;
    if (r * 2 > h)
        r = h / 2;

    sceGuDisable(GU_TEXTURE_2D);
    /* Centre block plus left/right blocks leaves the four corners empty,
       producing a soft rounded/octagonal silhouette. */
    fill_rect(x + r, y, w - 2 * r, h, color);
    fill_rect(x, y + r, r, h - 2 * r, color);
    fill_rect(x + w - r, y + r, r, h - 2 * r, color);
}

void prim_frame(int x, int y, int w, int h, int t, unsigned int color)
{
    if (t < 1)
        t = 1;
    sceGuDisable(GU_TEXTURE_2D);
    fill_rect(x, y, w, t, color);
    fill_rect(x, y + h - t, w, t, color);
    fill_rect(x, y, t, h, color);
    fill_rect(x + w - t, y, t, h, color);
}

void prim_line(int x0, int y0, int x1, int y1, unsigned int color)
{
    PVertex *v = (PVertex *)sceGuGetMemory(sizeof(PVertex) * 2);

    v[0].color = color;
    v[0].x = (short)x0;
    v[0].y = (short)y0;
    v[0].z = 0;
    v[0].pad = 0;

    v[1].color = color;
    v[1].x = (short)x1;
    v[1].y = (short)y1;
    v[1].z = 0;
    v[1].pad = 0;

    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_LINES,
                   GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D,
                   2, NULL, v);
}