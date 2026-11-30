/*
 * PSP Store - reusable UI components.
 */
#include "core/config.h"
#include "core/state.h"
#include "graphics/primitives.h"
#include "graphics/text.h"
#include "ui/components.h"

#define TAB_CELL_W   80
#define TAB_START_X  110

static const char *TAB_LABELS[TAB_COUNT] = {
    "Home", "Games", "Apps", "Settings"
};

void component_nav_bar(int selected_tab)
{
    int i;

    prim_rect(0, 0, SCR_WIDTH, NAV_HEIGHT, COL_NAV);
    prim_rect(0, NAV_HEIGHT - 1, SCR_WIDTH, 1, COL_NAV_EDGE);

    text_draw(12, 6, COL_TEXT, APP_NAME);

    for (i = 0; i < TAB_COUNT; i++) {
        int cell_x = TAB_START_X + i * TAB_CELL_W;
        int cx = cell_x + TAB_CELL_W / 2;
        const char *lbl = TAB_LABELS[i];
        int w = text_width(lbl);
        int tx = cx - w / 2;
        unsigned int col = (i == selected_tab) ? COL_TEXT : COL_TEXT_DIM;

        text_draw(tx, 6, col, lbl);

        if (i == selected_tab)
            prim_rect(cx - 16, NAV_HEIGHT - 4, 32, 2, COL_ACCENT);
    }
}

void component_selection_highlight(int x, int y, int w, int h, int pulse)
{
    unsigned int bc = color_mix(COL_ACCENT, COL_TEXT, (pulse * 3) & 255);

    prim_frame(x - 2, y - 2, w + 4, h + 4, 2, bc);
    prim_frame(x - 3, y - 3, w + 6, h + 6, 1, COL_ACCENT_DIM);
}

void component_hints(const char *text)
{
    prim_rect(0, SCR_HEIGHT - HINTS_HEIGHT, SCR_WIDTH, HINTS_HEIGHT, COL_NAV);
    prim_rect(0, SCR_HEIGHT - HINTS_HEIGHT, SCR_WIDTH, 1, COL_NAV_EDGE);
    text_draw_center(SCR_HEIGHT - HINTS_HEIGHT + 6, COL_TEXT_DIM, text);
}