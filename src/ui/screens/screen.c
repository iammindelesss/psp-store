/*
 * PSP Store - screen registry and shared screen renderer.
 *
 * Screens are data-driven. Each top-level tab maps to a root screen; the
 * Categories and Settings screens own selectable lists whose Cross handler
 * pushes a detail screen. Library, Search and Categories are backed by the
 * real, disk-backed catalogue (no invented entries): an empty catalogue
 * renders an honest empty state, and populated screens page through real
 * entries without loading the whole dataset into RAM.
 */
#include <stdio.h>
#include <string.h>

#include "catalogue/catalogue.h"
#include "core/config.h"
#include "core/state.h"
#include "graphics/primitives.h"
#include "graphics/text.h"
#include "input/keyboard.h"
#include "network/network.h"
#include "network/companion.h"
#include "network/download.h"
#include "ui/components.h"
#include "ui/navigation.h"
#include "ui/screen.h"

/* Real category names (not catalogue entries). */
static const char *const CATEGORIES[] = {
    "Action", "Adventure", "Racing", "Sports", "Simulation", "Strategy",
    "Fighting", "Platformer", "RPG", "Horror", "Puzzle", "Shooter",
    "Emulators", "Utilities", "Other"
};
#define NUM_CATEGORIES ((int)(sizeof(CATEGORIES) / sizeof(CATEGORIES[0])))

/* Settings actions (selectable rows). The list is static text; live network
   status is drawn in a separate panel above the list. */
typedef enum {
    SET_ACT_CONNECT = 0,
    SET_ACT_DISCONNECT,
    SET_ACT_REFRESH,
    SET_ACT_IMPORT,
    SET_ACT_ABOUT,
    SET_ACT_THEMES,
    SET_ACT_COMPANION_TOGGLE,   /* Use PC Companion: On/Off */
    SET_ACT_COMPANION_IP,       /* Companion IP: 192.168.1.x */
    SET_ACT_PROBE,              /* TEMPORARY diagnostic */
    SET_ACT_COUNT
} SettingsAction;

#define NUM_SETTINGS  SET_ACT_COUNT

/* Settings rows, built dynamically so companion rows show live status.
   g_settings_items is an array of pointers into g_settings_bufs, because
   component_list() expects const char *const * (array of pointers), not a
   2D char array (different memory layout). */
static char g_settings_bufs[SET_ACT_COUNT + 1][96];
static const char *g_settings_items[SET_ACT_COUNT + 1];

static void build_settings_items(void)
{
    int i = 0;
    char ip_buf[64];

    /* Wire each item pointer to its buffer. */
    for (int j = 0; j <= SET_ACT_COUNT; j++)
        g_settings_items[j] = g_settings_bufs[j];

    snprintf(g_settings_bufs[i], 96, "Connect to Wi-Fi"); i++;
    snprintf(g_settings_bufs[i], 96, "Disconnect"); i++;
    snprintf(g_settings_bufs[i], 96, "Refresh Catalogue"); i++;
    snprintf(g_settings_bufs[i], 96, "Import catalogue"); i++;
    snprintf(g_settings_bufs[i], 96, "About PSP Store"); i++;
    snprintf(g_settings_bufs[i], 96, "Themes"); i++;

    companion_get_ip(ip_buf, sizeof ip_buf);
    if (companion_is_enabled()) {
        snprintf(g_settings_bufs[i], 96,
                 "Use PC Companion: On (%s)", ip_buf[0] ? ip_buf : "not set");
    } else {
        snprintf(g_settings_bufs[i], 96, "Use PC Companion: Off");
    }
    i++;
    snprintf(g_settings_bufs[i], 96,
             "Companion IP: %s", ip_buf[0] ? ip_buf : "not set");
    i++;

    /* probe is last among the real options */
    snprintf(g_settings_bufs[i], 96, "HTTPS Diagnostic (temporary)");
    i++;

    /* i == SET_ACT_COUNT here: "Cancel" slot, shown only while an op is active */
    snprintf(g_settings_bufs[i], 96, "Cancel");
}

/* Upper bound on how many search/filter matches are held for display at once.
   This is a UI batch limit, not a catalogue limit: the store itself is
   unbounded and the Library browses every entry by global index. */
#define UI_MAX_RESULTS 1024

/* Cached result set for the current Search / Category screen. */
static int   g_res_idx[UI_MAX_RESULTS];
static int   g_res_count;
static int   g_res_valid;
static ScreenId g_res_for;
static int   g_res_param;
static char  g_res_query[64];

static void build_results(ScreenId id)
{
    if (id == SCR_LIBRARY) {
        g_res_count = catalogue_count();
        g_res_for = id;
        g_res_valid = 1;
        return;
    }

    if (g_res_valid && g_res_for == id) {
        if (id == SCR_SEARCH && strcmp(g_res_query, g_app.search_query) == 0)
            return;
        if (id == SCR_CATEGORY && g_res_param == g_app.param)
            return;
    }

    if (id == SCR_SEARCH) {
        g_res_count = catalogue_search(g_app.search_query, g_res_idx, UI_MAX_RESULTS);
        snprintf(g_res_query, sizeof g_res_query, "%s", g_app.search_query);
    } else if (id == SCR_CATEGORY) {
        g_res_count = catalogue_filter_category(CATEGORIES[g_app.param],
                                                g_res_idx, UI_MAX_RESULTS);
        g_res_param = g_app.param;
    } else {
        g_res_count = 0;
    }
    g_res_for = id;
    g_res_valid = 1;
}

/* Map a display slot to a global catalogue index. */
static int list_index(int slot)
{
    if (g_res_for == SCR_LIBRARY)
        return slot;
    if (slot < 0 || slot >= g_res_count)
        return -1;
    return g_res_idx[slot];
}

static const char *res_title(int slot, void *ctx)
{
    int idx;
    CatEntry *e;
    (void)ctx;
    idx = list_index(slot);
    if (idx < 0)
        return "";
    e = catalogue_get(idx);
    return e ? e->title : "";
}

/* ---- Cross handlers ---- */
static void act_categories(int sel)
{
    g_app.param = sel;
    nav_push(SCR_CATEGORY);
}

static void do_import(void)
{
    char path[300];
    CatImportStats st;

    snprintf(path, sizeof path, "%s%s", g_base_dir, "catalogue.manifest");
    if (catalogue_import_manifest(path, &st) != 0) {
        state_set_status("No manifest found");
        return;
    }
    screen_invalidate();
    state_set_status("Imported %d, %d dup, %d bad",
                     st.imported, st.duplicates, st.rejected);
}

/* ---- Downloads ---- */

/* Title provider for the Downloads list. Shows title, state and progress. */
static int g_dl_list_idx[UI_MAX_RESULTS];

static void build_download_results(void)
{
    int i, n = 0;
    for (i = 0; i < dl_count() && n < UI_MAX_RESULTS; i++) {
        g_dl_list_idx[n++] = i;
    }
}

static const char *dl_title(int slot, void *ctx)
{
    int idx = g_dl_list_idx[slot];
    DlEntry *dl = dl_get(idx);
    static char buf[128];
    const char *state_name;

    if (!dl)
        return "";

    switch (dl->state) {
    case DL_STATE_QUEUED:     state_name = "Queued";     break;
    case DL_STATE_DOWNLOADING:state_name = "Downloading";break;
    case DL_STATE_COMPLETED:  state_name = "Completed";  break;
    case DL_STATE_FAILED:     state_name = "Failed";     break;
    case DL_STATE_CANCELLED:  state_name = "Cancelled";  break;
    default:                  state_name = "Unknown";    break;
    }

    if (dl->state == DL_STATE_DOWNLOADING && dl->total_bytes > 0) {
        int pct = (int)((dl->bytes_downloaded * 100u) / dl->total_bytes);
        snprintf(buf, sizeof buf, "%s - %s (%d%%)",
                 dl->title, state_name, pct);
    } else {
        snprintf(buf, sizeof buf, "%s - %s", dl->title, state_name);
    }
    return buf;
}

static void act_entry_download(void)
{
    CatEntry *e;
    char url[256];
    char path[DL_PATH_MAX];

    e = catalogue_get(g_app.param);
    if (!e || e->download_url[0] == 0) {
        state_set_status("No download URL");
        return;
    }

    if (!companion_is_enabled()) {
        state_set_status("Enable PC Companion first");
        return;
    }

    if (companion_download_url(e->id, url, sizeof url) != 0) {
        state_set_status("Companion IP not set");
        return;
    }

    snprintf(path, sizeof path, "%s%s", dl_downloads_dir(), e->id);

    if (dl_add(e->id, e->title, url, path, "", "") >= 0) {
        state_set_status("Download queued: %s", e->title);
    } else {
        state_set_status("Download queue full");
    }
}

static void act_settings(int sel)
{
    switch (sel) {
    case SET_ACT_CONNECT:    network_connect();    break;
    case SET_ACT_DISCONNECT: network_disconnect(); break;
    case SET_ACT_REFRESH:    network_refresh();    break;
    case SET_ACT_IMPORT:     do_import();          break;
    case SET_ACT_ABOUT:      nav_push(SCR_ABOUT);  break;
    case SET_ACT_THEMES:     nav_push(SCR_THEME);  break;
    case SET_ACT_COMPANION_TOGGLE:
        companion_set_enabled(!companion_is_enabled());
        {
            char source[256];
            if (companion_source_url(source, sizeof source) == 0)
                network_set_source(source);
        }
        screen_invalidate();
        break;
    case SET_ACT_COMPANION_IP: {
        char ip_buf[64];
        companion_get_ip(ip_buf, sizeof ip_buf);
        state_set_status("Opening keyboard...");
        if (keyboard_open_text("Companion PC IP address",
                               ip_buf, sizeof ip_buf)) {
            state_set_status("Keyboard returned");
            if (!companion_validate_ip(ip_buf)) {
                state_set_status("Invalid IP address");
            } else {
                companion_set_ip(ip_buf);
                char source[256];
                if (companion_source_url(source, sizeof source) == 0)
                    network_set_source(source);
                state_set_status("Companion IP saved: %s", ip_buf);
            }
        } else {
            state_set_status("Keyboard cancelled or failed");
        }
        screen_invalidate();
        break;
    }
    case SET_ACT_PROBE:      network_probe();      break;  /* TEMPORARY */
    default:                                     break;
    }
}

/* Open the native keyboard, submit the query, show matches. */
static void do_search(void)
{
    char tmp[64];

    if (!keyboard_open_text("Search catalogue", tmp, sizeof tmp))
        return;   /* cancelled */

    snprintf(g_app.search_query, sizeof g_app.search_query, "%s", tmp);
    g_app.sel = 0;
    screen_invalidate();
    build_results(SCR_SEARCH);
    state_set_status("%d result%s", g_res_count, g_res_count == 1 ? "" : "s");
}

/* Open the detail screen for the entry in the given list slot. */
static void act_entry(int sel)
{
    int idx = list_index(sel);
    if (idx < 0)
        return;
    g_app.param = idx;
    nav_push(SCR_ENTRY);
}

/* ---- Registry queries ---- */
int screen_item_count(ScreenId id)
{
    switch (id) {
    case SCR_LIBRARY:
        return catalogue_count();
    case SCR_SEARCH:
    case SCR_CATEGORY:
        build_results(id);
        return g_res_count;
    case SCR_CATEGORIES: return NUM_CATEGORIES;
    case SCR_SETTINGS:
        return NUM_SETTINGS + (network_is_active() ? 1 : 0);
    case SCR_DOWNLOADS:
        build_download_results();
        return dl_count();
    default:             return 0;
    }
}

int screen_columns(ScreenId id)
{
    /* All current screens are single-column lists or empty states.
       Grid screens will return their column count here. */
    (void)id;
    return 1;
}

void screen_invalidate(void)
{
    g_res_valid = 0;
}

void screen_activate(ScreenId id, int sel)
{
    switch (id) {
    case SCR_CATEGORIES: act_categories(sel); break;
    case SCR_SETTINGS:
        if (sel >= NUM_SETTINGS)
            network_cancel();
        else
            act_settings(sel);
        break;
    case SCR_SEARCH:     do_search();         break;
    case SCR_LIBRARY:
    case SCR_CATEGORY:   build_results(id); act_entry(sel); break;
    case SCR_ENTRY:      act_entry_download(); break;
    case SCR_DOWNLOADS: {
        DlEntry *dl = dl_get(sel);
        if (dl && (dl->state == DL_STATE_QUEUED ||
                   dl->state == DL_STATE_DOWNLOADING))
            dl_cancel(sel);
        break;
    }
    default:                                 break;
    }
}

static const char *hint_for(ScreenId id)
{
    switch (id) {
    case SCR_SEARCH:
        return "X Type   O Back   L/R Tabs";
    case SCR_CATEGORIES:
    case SCR_SETTINGS:
    case SCR_LIBRARY:
    case SCR_CATEGORY:
        return "Up/Down Select   X Open   O Back   L/R Tabs";
    case SCR_ENTRY:
        return "X Download   O Back   L/R Tabs";
    case SCR_DOWNLOADS:
        return "Up/Down Select   X Cancel   O Back   L/R Tabs";
    case SCR_THEME:
    case SCR_ABOUT:
        return "O Back   L/R Tabs";
    default:
        return "L/R Tabs   Start Home";
    }
}

/* ---- Entry detail renderer ---- */
static void draw_entry(int index)
{
    CatEntry *e = catalogue_get(index);
    char line[96];
    int x = 24;
    int y = NAV_HEIGHT + 24;
    int w = SCR_WIDTH - 48;
    int h = SCR_HEIGHT - NAV_HEIGHT - HINTS_HEIGHT - 34;

    prim_round_rect(x, y, w, h, 8, COL_PANEL);
    prim_rect(x, y, 4, h, COL_ACCENT);

    if (!e) {
        component_empty_state("Entry unavailable",
                              "This catalogue entry could not be loaded.", "");
        return;
    }

    {
        int ty = y + 14;
        int tw = text_width(e->title);
        if (tw > w - 24)
            tw = w - 24;
        text_draw(x + 16, ty, COL_TEXT, e->title);
        prim_rect(x + 16, ty + 11, tw, 2, COL_ACCENT);
    }

    y += 34;

    snprintf(line, sizeof line, "By %s", e->developer[0] ? e->developer : "Unknown");
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    snprintf(line, sizeof line, "Version %s", e->version[0] ? e->version : "-");
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    snprintf(line, sizeof line, "Category: %s",
             e->category[0] ? e->category : "Uncategorised");
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    snprintf(line, sizeof line, "Type: %s", catalogue_type_name(e->type));
    text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;

    if (e->size > 0) {
        snprintf(line, sizeof line, "Size: %u KB", e->size / 1024u);
        text_draw(x + 16, y, COL_TEXT_DIM, line); y += 16;
    }

    {
        const char *flags = e->installed ? "Installed" : "Not installed";
        if (e->favourite)
            snprintf(line, sizeof line, "%s  |  Favourite", flags);
        else
            snprintf(line, sizeof line, "%s", flags);
        text_draw(x + 16, y, COL_ACCENT, line);
    }
}

/* ---- Settings: live network status panel ---- */
static const char *net_error_name(NetError e)
{
    switch (e) {
    case NET_ERR_NONE:           return "";
    case NET_ERR_SWITCH_OFF:     return "Wi-Fi switch off";
    case NET_ERR_NO_PROFILE:     return "no saved profile";
    case NET_ERR_CONNECT_TIMEOUT:return "connection timed out";
    case NET_ERR_INIT:           return "init failed";
    case NET_ERR_HTTP:           return "network error";
    case NET_ERR_BAD_RESPONSE:   return "bad response";
    case NET_ERR_CANCELLED:      return "cancelled";
    case NET_ERR_TOO_LARGE:      return "response too large";
    case NET_ERR_CONNECT_FAILED: return "connect failed";
    default:                     return "error";
    }
}

static void draw_net_status_panel(void)
{
    char line[128];
    char when[32];
    int x = 20;
    int y = NAV_HEIGHT + 22;
    int w = SCR_WIDTH - 40;
    int h = 54;

    prim_round_rect(x, y, w, h, 6, COL_PANEL);
    prim_rect(x, y, 4, h, COL_ACCENT_DIM);

    if (g_net.error != NET_ERR_NONE)
        snprintf(line, sizeof line, "Network: %s - %s",
                 network_state_name(g_net.state), net_error_name(g_net.error));
    else
        snprintf(line, sizeof line, "Network: %s",
                 network_state_name(g_net.state));
    text_draw(x + 12, y + 4, COL_TEXT, line);

    snprintf(line, sizeof line, "Status: %s",
             g_net.status[0] ? g_net.status : "-");
    text_draw(x + 12, y + 14, COL_TEXT_DIM, line);

    snprintf(line, sizeof line, "Source: %s", g_net.source);
    text_draw(x + 12, y + 24, COL_TEXT_DIM, line);

    network_format_last_refresh(when, sizeof when);
    snprintf(line, sizeof line, "Last refresh: %s", when);
    text_draw(x + 12, y + 34, COL_TEXT_DIM, line);

    if (g_net.last_refresh_valid || g_net.entries_retrieved > 0)
        snprintf(line, sizeof line, "Catalogue: %d  (+%d / %d dup / %d bad)",
                 catalogue_count(), g_net.entries_added,
                 g_net.entries_updated, g_net.entries_rejected);
    else
        snprintf(line, sizeof line, "Catalogue: %d entries (cached)",
                 catalogue_count());
    text_draw(x + 12, y + 44, COL_ACCENT, line);
}

/* Slim progress bar. percent fills to that value; when indet is set a moving
   segment shows the download portion whose length is not yet known. */
static void draw_progress_bar(int x, int y, int w, int h, int percent, int pulse,
                              int indet)
{
    int fill = 0;

    prim_rect(x, y, w, h, COL_PANEL_HI);
    prim_frame(x, y, w, h, 1, COL_ACCENT_DIM);

    if (percent > 100)
        percent = 100;
    if (percent > 0) {
        fill = (w * percent) / 100;
        if (fill > w)
            fill = w;
        if (fill > 1)
            prim_rect(x + 1, y + 1, fill - 1, h - 2, COL_ACCENT);
    }

    if (indet) {
        int rx = x + fill;
        int rw = w - fill;
        int seg = rw / 3;
        int pos;
        if (seg < 6)
            seg = 6;
        if (seg > rw)
            seg = rw;
        pos = (int)(((int)pulse * (rw + seg)) / 255) - seg;
        if (pos < 0)
            pos = 0;
        if (pos > rw - seg)
            pos = rw - seg;
        if (seg > 0 && rw > 0)
            prim_rect(rx + pos, y + 1, seg, h - 2, COL_ACCENT);
    }
}

/* Compact overall-progress strip pinned to the bottom of the screen (above the
   hints bar). Shows the current stage, a slim bar, the numeric percentage and
   bytes/records. It never covers the Settings options. */
static void draw_progress_strip(void)
{
    char right[64];
    int x = 6;
    int y = SCR_HEIGHT - HINTS_HEIGHT - 20;   /* 230 */
    int w = SCR_WIDTH - 12;                    /* 468 */
    int pct = network_overall_percent();
    int indet = (g_net.prog_stage == NET_STAGE_DOWNLOADING &&
                 g_net.prog_total == 0);

    /* Freeze the last overall value once the operation has ended. */
    if (pct >= 0)
        g_net.prog_percent = pct;
    pct = g_net.prog_percent;
    g_net.prog_indeterminate = indet;

    prim_round_rect(x, y, w, 20, 4, COL_PANEL);
    prim_rect(x, y, 3, 20, COL_ACCENT);

    text_draw(x + 8, y + 3, COL_ACCENT,
              network_stage_name(g_net.prog_stage));

    if (g_net.prog_stage == NET_STAGE_IMPORTING ||
        g_net.prog_stage == NET_STAGE_VALIDATING) {
        if (g_net.prog_records_total > 0)
            snprintf(right, sizeof right, "%d%%  %d/%d", pct,
                     g_net.prog_records_done, g_net.prog_records_total);
        else
            snprintf(right, sizeof right, "%d%%  %d", pct,
                     g_net.prog_records_done);
    } else if (g_net.prog_total > 0) {
        snprintf(right, sizeof right, "%d%%  %u/%u KB", pct,
                 g_net.prog_downloaded / 1024u, g_net.prog_total / 1024u);
    } else if (indet || g_net.prog_downloaded > 0) {
        snprintf(right, sizeof right, "%u KB", g_net.prog_downloaded / 1024u);
    } else {
        snprintf(right, sizeof right, "%d%%", pct);
    }
    text_draw_right(x + w - 8, y + 3, COL_TEXT_DIM, right);

    draw_progress_bar(x + 8, y + 13, w - 16, 5, pct, g_app.pulse, indet);
}

/* ---- Renderer ---- */
void screen_draw(ScreenId id, int sel, int tab)
{
    prim_rect_vgrad(0, 0, SCR_WIDTH, SCR_HEIGHT, COL_BG_TOP, COL_BG_BOTTOM);
    component_nav_bar(tab);

    switch (id) {
    case SCR_LIBRARY:
        component_header("Library");
        build_results(id);
        if (g_res_count > 0) {
            char info[64];
            if (g_net.last_refresh_valid)
                snprintf(info, sizeof info, "%d entries - refreshed", g_res_count);
            else
                snprintf(info, sizeof info, "%d entries - cached", g_res_count);
            text_draw_right(SCR_WIDTH - 12, NAV_HEIGHT + 8, COL_TEXT_DIM, info);
            component_list_source(res_title, (void *)0, g_res_count, sel,
                                  g_app.pulse, 20, NAV_HEIGHT + 26,
                                  SCR_WIDTH - 40, 18, 8);
        } else
            component_empty_state("No entries yet",
                                  "Your catalogue is empty.",
                                  "Refresh from Settings (needs Wi-Fi)");
        break;

    case SCR_SEARCH:
        component_header("Search");
        build_results(id);
        if (g_res_count > 0)
            component_list_source(res_title, (void *)0, g_res_count, sel,
                                  g_app.pulse, 20, NAV_HEIGHT + 26,
                                  SCR_WIDTH - 40, 18, 8);
        else if (g_app.search_query[0] == 0)
            component_empty_state("Search",
                                  "Press X to search by title or description.",
                                  "");
        else
            component_empty_state("No results",
                                  "Nothing matched your search.",
                                  "");
        break;

    case SCR_DOWNLOADS: {
        component_header("Downloads");
        build_download_results();
        if (dl_count() > 0) {
            component_list_source(dl_title, (void *)0, dl_count(), sel,
                                  g_app.pulse, 20, NAV_HEIGHT + 26,
                                  SCR_WIDTH - 40, 18, 8);
        } else {
            component_empty_state("No downloads",
                                  "Your download queue appears here.",
                                  "Download from an entry detail screen");
        }
        break;
    }

    case SCR_CATEGORIES:
        component_header("Categories");
        component_list(CATEGORIES, NUM_CATEGORIES, sel, g_app.pulse,
                       20, NAV_HEIGHT + 26, SCR_WIDTH - 40, 18, 8);
        break;

    case SCR_CATEGORY: {
        char title[64];
        snprintf(title, sizeof title, "%s", CATEGORIES[g_app.param]);
        component_header(title);
        build_results(id);
        if (g_res_count > 0)
            component_list_source(res_title, (void *)0, g_res_count, sel,
                                  g_app.pulse, 20, NAV_HEIGHT + 26,
                                  SCR_WIDTH - 40, 18, 8);
        else
            component_empty_state("Empty category",
                                  "No entries in this category yet.",
                                  "");
        break;
    }

    case SCR_FAVOURITES:
        component_header("Favourites");
        component_empty_state("No favourites",
                              "Favourited games appear here.",
                              "Favourites arrive in a later milestone");
        break;

    case SCR_APPS:
        component_header("Apps");
        component_empty_state("No apps",
                              "Homebrew apps appear here.",
                              "Apps arrive in a later milestone");
        break;

    case SCR_MEDIA:
        component_header("Media");
        component_empty_state("No media",
                              "Screenshots and videos appear here.",
                              "Media arrives in a later milestone");
        break;

    case SCR_SETTINGS: {
        int count = screen_item_count(SCR_SETTINGS);
        component_header("Settings");
        draw_net_status_panel();
        build_settings_items();
        component_list((const char *const *)g_settings_items, count, sel,
                       g_app.pulse, 20, NAV_HEIGHT + 78, SCR_WIDTH - 40, 13, 8);
        if (g_net.prog_stage != NET_STAGE_IDLE)
            draw_progress_strip();
        break;
    }

    case SCR_THEME:
        component_header("Themes");
        component_empty_state("Themes",
                              "Theme selection arrives later.",
                              "");
        break;

    case SCR_ABOUT:
        component_header("About");
        component_about();
        break;

    case SCR_ENTRY: {
        char title[64];
        CatEntry *e = catalogue_get(g_app.param);
        snprintf(title, sizeof title, "%s",
                 (e && e->title[0]) ? e->title : "Details");
        component_header(title);
        draw_entry(g_app.param);
        break;
    }

    default:
        break;
    }

    component_hints(hint_for(id));

    if (g_app.status_timer > 0) {
        int w = text_width(g_app.status);
        int x = (SCR_WIDTH - w) / 2;
        if (x < 8)
            x = 8;
        prim_round_rect(x - 8, 232, w + 16, 16, 4, COL_PANEL);
        text_draw(x, 236, COL_ACCENT, g_app.status);
    }
}