/*
 * PSP Store - bitmap font text rendering.
 *
 * A public-domain 8x8 bitmap font (font8x8_basic by Daniel Hepper, based on
 * the IBM VGA public-domain fonts) is baked into an RGBA texture atlas at
 * start-up. Text is drawn as GU textured quads (GU_SPRITES) tinted per vertex,
 * so the same atlas serves silver, dim and accent text with alpha edges.
 */
#ifndef PSPSTORE_TEXT_H
#define PSPSTORE_TEXT_H

/* Build the font atlas and upload it. Call once after graphics_init(). */
void text_init(void);

/* Draw a single line of text at pixel position (x, y). */
void text_draw(int x, int y, unsigned int color, const char *s);

/* Draw text scaled by an integer factor (1 = 8px tall, 2 = 16px tall). */
void text_draw_scale(int x, int y, int scale, unsigned int color, const char *s);

/* Pixel width of a string at scale 1 / at the given scale. */
int  text_width(const char *s);
int  text_width_scale(const char *s, int scale);

/* Horizontally centred / right-aligned helpers. */
void text_draw_center(int y, unsigned int color, const char *s);
void text_draw_right(int right_x, int y, unsigned int color, const char *s);

#endif /* PSPSTORE_TEXT_H */