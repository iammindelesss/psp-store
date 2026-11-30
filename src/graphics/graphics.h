/*
 * PSP Store - GU graphics core.
 *
 * Owns the entire graphics pipeline: GU initialisation, the draw/display/
 * depth buffers, per-frame begin/clear/end and the buffer swap. No other
 * module talks to the display list or the framebuffers directly.
 */
#ifndef PSPSTORE_GRAPHICS_H
#define PSPSTORE_GRAPHICS_H

/* Initialise GU and the double-buffered 32-bit pipeline. 0 on success. */
int  graphics_init(void);

/* Shut GU down. */
void graphics_term(void);

/* Start a frame, clear colour+depth to clear_color (0xAABBGGRR). */
void graphics_begin(unsigned int clear_color);

/* Finish the frame, wait for vblank and swap the display/draw buffers. */
void graphics_end(void);

#endif /* PSPSTORE_GRAPHICS_H */