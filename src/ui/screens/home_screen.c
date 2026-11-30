/*
 * PSP Store - home screen (Milestone 1).
 *
 * A believable store "home": charcoal gradient, near-black navigation bar,
 * a hero panel and a row of selectable tiles with an animated selection
 * indicator. No catalogue, networking or download functionality yet.
 */
#include "core/config.h"
#include "core/state.h"
#include "graphics/primitives.h"
#include "graphics/text.h"
#include "ui/components.h"
#include "ui/screens/home_screen.h"

static const char *TILE_LABELS[NUM_TILES] = {
    "Featured", "Categories", "New", "About"
};

void home_screen_draw(void)
{
    int i;

    /* Background */
    prim_rect_vgrad(0, 0, SCR_WIDTH, SCR_HEIGHT, COL_BG_TOP, COL_BG_BOTTOM);

    /* Navigation */
    component_nav_bar(g_app.tab);

    /* Hero panel */
    prim_round_rect(20, 44, 440, 84, 8, COL_PANEL);
    prim_rect(20, 52, 4, 68, COL_ACCENT);
    text_draw(34, 56, COL_TEXT, "Welcome to PSP Store");
    text_draw(34, 74, COL_TEXT_DIM, "Native homebrew for your PSP");
    text_draw(34, 94, COL_ACCENT, "Milestone 1 - Graphics Foundation");

    /* Tile row */
    for (i = 0; i < NUM_TILES; i++) {
        int x = 20 + i * (104 + 8);
        int y = 140;
        int w = 104;
        int h = 92;

        prim_round_rect(x, y, w, h, 6, (i == g_app.sel) ? COL_PANEL_HI : COL_PANEL);
        prim_rect(x + 10, y + 10, w - 20, 40, (i == g_app.sel) ? COL_ACCENT : COL_ACCENT_DIM);
        text_draw(x + 10, y + 58, COL_TEXT, TILE_LABELS[i]);

        if (i == g_app.sel)
            component_selection_highlight(x, y, w, h, g_app.pulse);
    }

    /* Hints */
    component_hints("L/R Tabs   D-pad Select   X Choose   O Back");

    /* Transient status line */
    if (g_app.status_timer > 0) {
        int w = text_width(g_app.status);
        int x = (SCR_WIDTH - w) / 2;
        if (x < 8)
            x = 8;
        prim_round_rect(x - 8, 232, w + 16, 16, 4, COL_PANEL);
        text_draw(x, 236, COL_ACCENT, g_app.status);
    }
}