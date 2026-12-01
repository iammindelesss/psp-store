/*
 * PSP Store - global configuration and visual theme.
 *
 * All colours are 32-bit in the 0xAABBGGRR layout used by GU_PSM_8888
 * (identical to the GU_RGBA() macro). The screen is 480x272, drawn into a
 * 512-wide stride buffer as required by the PSP display/GE.
 */
#ifndef PSPSTORE_CONFIG_H
#define PSPSTORE_CONFIG_H

#define APP_NAME    "PSP STORE"
#define APP_VERSION "0.4 (Milestone 3)"

/* Display geometry */
#define SCR_WIDTH   480
#define SCR_HEIGHT  272
#define BUF_WIDTH   512
#define PIXEL_SIZE  4
#define FRAME_SIZE  (BUF_WIDTH * SCR_HEIGHT * PIXEL_SIZE)

/* Layout */
#define NAV_HEIGHT    44   /* two rows of tab cells */
#define HINTS_HEIGHT  22

/* 0xAABBGGRR colour helper (opaque) */
#define RGB(r, g, b) \
    ((unsigned int)(0xFF000000u | ((unsigned int)(b) << 16) | ((unsigned int)(g) << 8) | (unsigned int)(r)))

/* Charcoal / silver / restrained-blue theme (unchanged from Milestone 1) */
#define COL_BG_TOP      RGB(22, 24, 30)
#define COL_BG_BOTTOM   RGB(9, 10, 14)
#define COL_NAV         RGB(7, 8, 11)
#define COL_NAV_EDGE    RGB(38, 42, 52)
#define COL_TEXT        RGB(232, 235, 240)
#define COL_TEXT_DIM    RGB(122, 128, 140)
#define COL_ACCENT      RGB(74, 144, 255)
#define COL_ACCENT_DIM  RGB(38, 66, 112)
#define COL_PANEL       RGB(26, 29, 36)
#define COL_PANEL_HI    RGB(35, 39, 48)

#endif /* PSPSTORE_CONFIG_H */