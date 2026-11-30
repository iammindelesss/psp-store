/*
 * PSP Store - 2D drawing primitives built on GU sprites/lines.
 *
 * Every primitive emits GU geometry; nothing writes pixels into a framebuffer
 * directly. Texture mapping is disabled for solid primitives and re-enabled by
 * the text module when needed.
 */
#ifndef PSPSTORE_PRIMITIVES_H
#define PSPSTORE_PRIMITIVES_H

/* Filled rectangle. */
void prim_rect(int x, int y, int w, int h, unsigned int color);

/* Filled rectangle with a vertical colour gradient (top -> bottom). */
void prim_rect_vgrad(int x, int y, int w, int h, unsigned int top, unsigned int bottom);

/* Filled rectangle with cut (rounded) corners. */
void prim_round_rect(int x, int y, int w, int h, int r, unsigned int color);

/* Rectangular outline of thickness t. */
void prim_frame(int x, int y, int w, int h, int t, unsigned int color);

/* 1-pixel line. */
void prim_line(int x0, int y0, int x1, int y1, unsigned int color);

/* Linear blend between two 0xAABBGGRR colours, t = 0..255 (0 = a, 255 = b). */
unsigned int color_mix(unsigned int a, unsigned int b, int t);

#endif /* PSPSTORE_PRIMITIVES_H */