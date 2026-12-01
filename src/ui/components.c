/*
 * PSP Store - reusable UI components.
 */
#include <stdio.h>

#include "core/config.h"
#include "core/state.h"
#include "graphics/primitives.h"
#include "graphics/text.h"
#include "ui/components.h"

#define TAB_COLS   4
#define TAB_CELL_W (SCR_WIDTH / TAB_COLS)   /* 120 */
#define TAB_ROW_H  22

static const char *TAB_LABELS[TAB_COUNT] = {
    "Library", "Search", "Downloads", "Categories",
    "Favourites", "Apps", "Media", "Settings"
};

void component_nav_bar(int selected_tab)
{
    int i;

    prim_rect(0, 0, SCR_WIDTH, NAV_HEIGHT, COL_NAV);

    for (i = 0; i < TAB_COUNT; i++) {
        int row = i / TAB_COLS;
        int col = i % TAB_COLS;
        int x = col * TAB_CELL_W;
        int y = row * TAB_ROW_H;
        int cx = x + TAB_CELL_W / 2;
        const char *lbl = TAB_LABELS[i];
        int w = text_width(lbl);
        int tx = cx - w / 2;
        int ty = y + (TAB_ROW_H - 8) / 2;
        int active = (i == selected_tab);

        if (active)
            prim_rect(x + 3, y + 2, TAB_CELL_W - 6, TAB_ROW_H - 4, COL_PANEL_HI);

        text_draw(tx, ty, active ? COL_ACCENT : COL_TEXT_DIM, lbl);

        if (active)
            prim_rect(x + 8, y + TAB_ROW_H - 3, TAB_CELL_W - 16, 2, COL_ACCENT);
    }

    prim_rect(0, NAV_HEIGHT - 1, SCR_WIDTH, 1, COL_NAV_EDGE);
}

void component_header(const char *title)
{
    int y = NAV_HEIGHT + 8;
    int w = text_width(title);

    text_draw(12, y, COL_TEXT, title);
    if (w > SCR_WIDTH - 24)
        w = SCR_WIDTH - 24;
    prim_rect(12, y + 11, w, 2, COL_ACCENT);
}

void component_empty_state(const char *title, const char *msg, const char *hint)
{
    int x = 50;
    int y = NAV_HEIGHT + 34;
    int w = SCR_WIDTH - 100;
    int h = 130;
    int tw;

    prim_round_rect(x, y, w, h, 8, COL_PANEL);
    prim_rect(x, y, 4, h, COL_ACCENT_DIM);

    tw = text_width(title);
    text_draw((SCR_WIDTH - tw) / 2, y + 24, COL_TEXT, title);

    if (msg && msg[0])
        text_draw_center(y + 56, COL_TEXT_DIM, msg);
    if (hint && hint[0])
        text_draw_center(y + 92, COL_ACCENT, hint);
}

void component_list(const char *const *items, int count, int sel, int pulse,
                    int x, int y, int w, int row_h, int max_rows)
{
    int top = 0;
    int r;

    (void)pulse;

    if (count <= 0 || max_rows < 1)
        return;
    if (sel < 0)
        sel = 0;
    if (sel >= count)
        sel = count - 1;

    /* Keep the selection inside the visible window. */
    if (sel < top)
        top = sel;
    if (sel >= top + max_rows)
        top = sel - max_rows + 1;
    if (top > count - max_rows)
        top = count - max_rows;
    if (top < 0)
        top = 0;

    for (r = 0; r < max_rows; r++) {
        int idx = top + r;
        int ry;
        int active;

        if (idx >= count)
            break;
        ry = y + r * row_h;
        active = (idx == sel);

        prim_rect(x, ry, w, row_h - 2, active ? COL_PANEL_HI : COL_PANEL);
        if (active) {
            prim_rect(x, ry, 4, row_h - 2, COL_ACCENT);
            prim_frame(x, ry, w, row_h - 2, 1, COL_ACCENT_DIM);
        }
        text_draw(x + 10, ry + (row_h - 2 - 8) / 2,
                  active ? COL_TEXT : COL_TEXT_DIM, items[idx]);
    }
}

void component_list_source(ComponentTitleFn fn, void *ctx, int count, int sel,
                           int pulse, int x, int y, int w, int row_h,
                           int max_rows)
{
    int top = 0;
    int r;

    (void)pulse;

    if (!fn || count <= 0 || max_rows < 1)
        return;
    if (sel < 0)
        sel = 0;
    if (sel >= count)
        sel = count - 1;

    /* Keep the selection inside the visible window. */
    if (sel < top)
        top = sel;
    if (sel >= top + max_rows)
        top = sel - max_rows + 1;
    if (top > count - max_rows)
        top = count - max_rows;
    if (top < 0)
        top = 0;

    for (r = 0; r < max_rows; r++) {
        int idx = top + r;
        int ry;
        int active;
        const char *title;

        if (idx >= count)
            break;
        ry = y + r * row_h;
        active = (idx == sel);
        title = fn(idx, ctx);
        if (!title)
            title = "";

        prim_rect(x, ry, w, row_h - 2, active ? COL_PANEL_HI : COL_PANEL);
        if (active) {
            prim_rect(x, ry, 4, row_h - 2, COL_ACCENT);
            prim_frame(x, ry, w, row_h - 2, 1, COL_ACCENT_DIM);
        }
        text_draw(x + 10, ry + (row_h - 2 - 8) / 2,
                  active ? COL_TEXT : COL_TEXT_DIM, title);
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

void component_about(void)
{
    char buf[64];
    int x = 30;
    int y = NAV_HEIGHT + 20;
    int w = SCR_WIDTH - 60;
    int h = 180;

    prim_round_rect(x, y, w, h, 8, COL_PANEL);
    prim_rect(x, y, 4, h, COL_ACCENT);

    text_draw(x + 18, y + 16, COL_ACCENT, APP_NAME);

    snprintf(buf, sizeof buf, "Version %s", APP_VERSION);
    text_draw(x + 18, y + 34, COL_TEXT, buf);

    text_draw(x + 18, y + 58, COL_TEXT_DIM, "Milestone 4");
    text_draw(x + 18, y + 70, COL_TEXT, "Networking & Online Catalogue");

    text_draw(x + 18, y + 96, COL_TEXT_DIM, "A native homebrew store for the PSP.");
    text_draw(x + 18, y + 108, COL_TEXT_DIM, "Disk-backed catalogue, Wi-Fi, online");
    text_draw(x + 18, y + 120, COL_TEXT_DIM, "refresh and downloads in later milestones.");
}