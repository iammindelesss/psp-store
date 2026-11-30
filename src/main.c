/*
 * PSP STORE  -  Stage 4: UI skeleton
 *   - icon-only tab bar, L/R to switch, animated highlight
 *   - Library / Categories / Favourites grids, game detail page
 *   - 5 themes (saved), favourites (saved)
 *   - reads catalogue.tsv from the same folder as EBOOT.PBP
 * Search keyboard, downloads and updates are later stages (placeholders here).
 *
 * Drawing: straight to the PSP framebuffer (double buffered). Text uses the
 * built-in debug font, so text sits on a 7x8 pixel grid.
 */
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspge.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <pspnet_apctl.h>
#include <psputility_netmodules.h>
#include <psphttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("PSPSTORE", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER);

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512
#define FRAME_SIZE (BUF_W * SCR_H * 4)

#define MAX_GAMES 600
#define MAX_DOWNLOADS 64
#define MAX_TSV (400 * 1024)
#define NCATS 18
#define VERSION "0.2 (repaired)"
#define DIAG 1
#define ANIM 0
#define USE_DEBUG_TEXT 0

#define RGB(r, g, b) (0xFF000000u | ((unsigned)(b) << 16) | ((unsigned)(g) << 8) | (unsigned)(r))

#ifdef HOST_TEST
#define UNCACHED(p) ((char *)(p))
#else
#define UNCACHED(p) ((char *)((unsigned)(p) | 0x40000000))
#endif

/* ------------------------------------------------------------------ data */
typedef struct {
    char id[40];
    char title[48];
    char cats[48];
    char lic[24];
    char ftype[8];
    unsigned size;
    char desc[200];
    unsigned cat_mask;
    int fav;
    char developer[40];
    char version[16];
    char source[24];
    char project_url[128];
    char download_url[128];
    char cover_path[128];
} Game;

static Game games[MAX_GAMES];
static int ngames = 0;
static int net_ready = 0;
static volatile int net_state = 0;
static char net_ip[16] = "0.0.0.0";
static volatile int net_connecting = 0;
static int net_init(void);
static void net_connect_start(void);
static int is_duplicate_title(const char *title);

/* ---- download manager (offline queue only) ---- */
typedef enum { DL_QUEUED, DL_CONNECTING, DL_DOWNLOADING, DL_VERIFYING, DL_COMPLETED, DL_FAILED, DL_CANCELLED } DownloadState;
typedef struct {
    char id[40];
    char title[48];
    char url[128];
    char dest[128];
    DownloadState state;
    unsigned downloaded;
    unsigned total;
    char error[64];
    int used;
} DownloadJob;
static DownloadJob dlq[MAX_DOWNLOADS];
static int ndlq = 0;
static int dl_sel = 0;

static const char *dl_state_name(DownloadState s) {
    switch (s) {
    case DL_QUEUED: return "Queued";
    case DL_CONNECTING: return "Connecting";
    case DL_DOWNLOADING: return "Downloading";
    case DL_VERIFYING: return "Verifying";
    case DL_COMPLETED: return "Completed";
    case DL_FAILED: return "Failed";
    case DL_CANCELLED: return "Cancelled";
    }
    return "Unknown";
}

/* ---- modular source registry (metadata only, no fake entries) ---- */
typedef enum { SRC_UNKNOWN, SRC_OK, SRC_FAIL, SRC_BLOCKED } SrcStatus;
typedef struct {
    const char *name;
    const char *url;
    SrcStatus status;
    unsigned last_update;
    int entry_count;
    char last_error[64];
} Source;
static Source sources[] = {
    {"Brewology", "https://store.brewology.com/psp/", SRC_UNKNOWN, 0, 0, ""},
    {"GameBrew", "https://www.gamebrew.org/", SRC_UNKNOWN, 0, 0, ""},
    {"PSPDEV Homebrew", "https://github.com/pspdev/homebrew", SRC_UNKNOWN, 0, 0, ""},
    {"PSP Homebrew Community", "https://github.com/psp-homebrew-community", SRC_UNKNOWN, 0, 0, ""},
    {"PPSSPP Demos/Homebrew", "https://www.ppsspp.org/", SRC_UNKNOWN, 0, 0, ""},
    {"Archive.org PSP Homebrew", "https://archive.org/details/psp-homebrew", SRC_UNKNOWN, 0, 0, ""},
};
#define NSOURCES (sizeof(sources)/sizeof(sources[0]))
static int vis[MAX_GAMES];
static int nvis = 0;
static int cat_count[NCATS];
static int using_demo = 0;

static const char *CATS[NCATS] = {"Action", "Adventure", "Racing", "Sports", "Simulation", "Strategy", "Fighting",
                                  "Platformer", "RPG", "Horror", "Puzzle", "Shooter", "Emulators", "Utilities",
                                  "Development tools", "Music", "Video", "Other"};

typedef struct {
    const char *name;
    unsigned bg1, bg2, panel, bar, text, dim, accent;
} Theme;

static const Theme THEMES[5] = {
    {"Midnight", RGB(10, 10, 13), RGB(22, 24, 30), RGB(34, 37, 45), RGB(18, 19, 24), RGB(232, 235, 240), RGB(120, 126, 138), RGB(70, 140, 255)},
    {"Ocean", RGB(5, 12, 24), RGB(8, 30, 52), RGB(14, 48, 76), RGB(6, 20, 36), RGB(220, 240, 250), RGB(100, 150, 175), RGB(0, 200, 230)},
    {"Crimson", RGB(10, 6, 6), RGB(30, 10, 12), RGB(48, 20, 22), RGB(18, 8, 9), RGB(240, 230, 230), RGB(150, 110, 110), RGB(230, 40, 50)},
    {"Emerald", RGB(6, 12, 9), RGB(12, 32, 22), RGB(22, 52, 38), RGB(9, 20, 14), RGB(225, 235, 230), RGB(120, 150, 135), RGB(50, 210, 130)},
    {"Classic PSP", RGB(24, 70, 160), RGB(8, 28, 80), RGB(40, 100, 190), RGB(14, 40, 100), RGB(245, 248, 255), RGB(160, 190, 235), RGB(255, 255, 255)},
};

static const unsigned PALETTE[8] = {RGB(200, 70, 70), RGB(70, 140, 220), RGB(80, 180, 110), RGB(220, 160, 50),
                                    RGB(160, 90, 200), RGB(60, 190, 190), RGB(220, 110, 150), RGB(130, 130, 220)};

static int theme_idx = 0;
#define TH THEMES[theme_idx]

static char base_dir[256] = "ms0:/PSP/GAME/PSPSTORE/";

/* ------------------------------------------------------------- app state */
enum { T_LIB, T_SEARCH, T_DOWN, T_CAT, T_FAV, T_APPS, T_MEDIA, T_SET, T_COUNT };

static int running = 1;
static int tab = T_LIB;
static int ind_x = 72;       /* animated tab indicator position */
static int view = 0;         /* 0 = browsing, 1 = game detail */
static int detail_game = 0;
static int mode = 0;         /* 0 all, 1 category, 2 favourites */
static int cat_filter = 0;
static int cat_sel = 0;
static int cat_browse = 0;
static int sel = 0, scroll = 0;
static int set_sel = 0;
static const char *KB_ROWS[4][11];
static int sort_mode = 0; /* 0 A-Z, 1 Z-A */
static int frame = 0;
static char search_buf[64] = "";
static int search_len = 0;
static int kb_row = 0, kb_col = 0;
static int kb_shift = 0;
static int kb_mode = 0; /* 0 = keyboard, 1 = results */
static char status[64] = "";
static int status_timer = 0;

/* --------------------------------------------------------------- graphics */
static unsigned *draw_buf;
static int back = 1;

static void gfx_init(void) {
    pspDebugScreenInit();
    pspDebugScreenEnableBackColor(0); /* transparent text background */
    sceDisplaySetMode(0, SCR_W, SCR_H);
}

static void gfx_begin(void) {
    draw_buf = (unsigned *)(UNCACHED(sceGeEdramGetAddr()) + back * FRAME_SIZE);
    pspDebugScreenSetBase((u32 *)draw_buf);
}

static void gfx_end(void) {
    sceDisplayWaitVblankStart();
    sceDisplaySetFrameBuf((void *)(UNCACHED(sceGeEdramGetAddr()) + back * FRAME_SIZE), BUF_W,
                          PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
    back ^= 1;
}

static unsigned mix(unsigned a, unsigned b, int t) { /* t: 0..255 (0 = a, 255 = b) */
    unsigned ar = a & 255, ag = (a >> 8) & 255, ab = (a >> 16) & 255;
    unsigned br = b & 255, bg = (b >> 8) & 255, bb = (b >> 16) & 255;
    unsigned r = (ar * (255 - t) + br * t) / 255;
    unsigned g = (ag * (255 - t) + bg * t) / 255;
    unsigned bl = (ab * (255 - t) + bb * t) / 255;
    return RGB(r, g, bl);
}

static void rect(int x, int y, int w, int h, unsigned c) {
    int x2 = x + w, y2 = y + h, i, j;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x2 > SCR_W) x2 = SCR_W;
    if (y2 > SCR_H) y2 = SCR_H;
    for (j = y; j < y2; j++)
        for (i = x; i < x2; i++) draw_buf[j * BUF_W + i] = c;
}

static void rrect(int x, int y, int w, int h, unsigned c) { /* rounded corners */
    rect(x + 1, y, w - 2, h, c);
    rect(x, y + 1, w, h - 2, c);
}

static void frame_rect(int x, int y, int w, int h, int t, unsigned c) {
    rect(x, y, w, t, c);
    rect(x, y + h - t, w, t, c);
    rect(x, y, t, h, c);
    rect(x + w - t, y, t, h, c);
}

static void ring(int cx, int cy, int r, int th, unsigned c) {
    int x, y, ri = (r - th) * (r - th), ro = r * r;
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++) {
            int d = x * x + y * y;
            if (d <= ro && d >= ri) rect(cx + x, cy + y, 1, 1, c);
        }
}

static void disc(int cx, int cy, int r, unsigned c) {
    int x, y;
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++)
            if (x * x + y * y <= r * r) rect(cx + x, cy + y, 1, 1, c);
}

static void line(int x0, int y0, int x1, int y1, unsigned c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, e2;
    for (;;) {
        rect(x0, y0, 2, 2, c);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void text(int cx, int cy, unsigned c, const char *s) { /* cell coords: 7x8 px */
#if USE_DEBUG_TEXT
    pspDebugScreenSetXY(cx, cy);
    pspDebugScreenSetTextColor(c);
    pspDebugScreenPuts(s);
#else
    (void)cx; (void)cy; (void)c; (void)s;
#endif
}

static void text_center(int cy, unsigned c, const char *s) {
    int n = (int)strlen(s), cx = (68 - n) / 2;
    if (cx < 0) cx = 0;
    text(cx, cy, c, s);
}

static void text_trunc(int cx, int cy, unsigned c, const char *s, int maxc) {
    char buf[80];
    int n = (int)strlen(s);
    if (maxc > 78) maxc = 78;
    if (n > maxc) {
        memcpy(buf, s, maxc - 1);
        buf[maxc - 1] = '~';
        buf[maxc] = 0;
    } else {
        strcpy(buf, s);
    }
    text(cx, cy, c, buf);
}

static void wrap_text(int cx, int cy, int maxc, int maxrows, unsigned c, const char *s) {
    char line_buf[80];
    int row = 0;
    while (*s && row < maxrows) {
        int len = (int)strlen(s), cut;
        if (len <= maxc) {
            cut = len;
        } else {
            cut = maxc;
            while (cut > 0 && s[cut] != ' ') cut--;
            if (cut == 0) cut = maxc;
        }
        memcpy(line_buf, s, cut);
        line_buf[cut] = 0;
        text(cx, cy + row, c, line_buf);
        s += cut;
        while (*s == ' ') s++;
        row++;
    }
}

/* ------------------------------------------------------------------ icons */
static void icon(int id, int cx, int cy, unsigned c, unsigned barc) {
    int i;
    switch (id) {
    case T_LIB: /* bookshelf */
        rect(cx - 9, cy - 6, 4, 14, c);
        rect(cx - 4, cy - 9, 4, 17, c);
        rect(cx + 1, cy - 7, 4, 15, c);
        rect(cx + 6, cy - 5, 3, 13, c);
        rect(cx - 10, cy + 8, 20, 2, c);
        break;
    case T_SEARCH: /* magnifying glass */
        ring(cx - 2, cy - 2, 7, 2, c);
        line(cx + 3, cy + 3, cx + 9, cy + 9, c);
        break;
    case T_DOWN: /* download arrow */
        rect(cx - 2, cy - 9, 4, 10, c);
        for (i = 0; i < 7; i++) rect(cx - 7 + i, cy + 1 + i, 15 - 2 * i, 1, c);
        rect(cx - 9, cy + 9, 18, 2, c);
        break;
    case T_CAT: /* folder */
        rect(cx - 10, cy - 7, 9, 3, c);
        rect(cx - 10, cy - 4, 20, 13, c);
        rect(cx - 8, cy - 1, 16, 8, barc);
        break;
    case T_FAV: /* heart */
        disc(cx - 4, cy - 3, 4, c);
        disc(cx + 4, cy - 3, 4, c);
        for (i = 0; i < 10; i++) {
            int half = 8 - i * 8 / 10;
            rect(cx - half, cy - 1 + i, half * 2 + 1, 1, c);
        }
        break;
    case T_APPS: /* application icon: window */
        frame_rect(cx - 9, cy - 9, 18, 18, 2, c);
        rect(cx - 7, cy - 7, 14, 6, barc);
        rect(cx - 7, cy + 1, 14, 6, barc);
        break;
    case T_MEDIA: /* music/video note */
        rect(cx - 4, cy - 9, 4, 14, c);
        disc(cx + 4, cy + 5, 4, c);
        disc(cx - 6, cy + 5, 4, c);
        break;
    case T_SET: { /* gear */
        static const int dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        static const int dy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
        for (i = 0; i < 8; i++) rect(cx + dx[i] * 8 - 1, cy + dy[i] * 8 - 1, 3, 3, c);
        disc(cx, cy, 6, c);
        disc(cx, cy, 2, barc);
        break;
    }
    }
}

/* ----------------------------------------------------------- game helpers */
static void copy(char *dst, int n, const char *src) {
    strncpy(dst, src, n - 1);
    dst[n - 1] = 0;
}

static void format_size(unsigned bytes, char *out) {
    if (bytes == 0) strcpy(out, "unknown");
    else if (bytes < 1048576) sprintf(out, "%u KB", bytes / 1024);
    else sprintf(out, "%u.%u MB", bytes / 1048576, (bytes % 1048576) * 10 / 1048576);
}

static void add_game(const char *id, const char *title, const char *cats, const char *lic, const char *ftype,
                     unsigned size, const char *desc) {
    Game *g;
    int i;
    if (ngames >= MAX_GAMES) return;
    if (is_duplicate_title(title)) return;
    g = &games[ngames++];
    memset(g, 0, sizeof(*g));
    copy(g->id, sizeof g->id, id);
    copy(g->title, sizeof g->title, title);
    copy(g->cats, sizeof g->cats, cats);
    copy(g->lic, sizeof g->lic, lic);
    copy(g->ftype, sizeof g->ftype, ftype);
    copy(g->desc, sizeof g->desc, desc);
    g->size = size;
    for (i = 0; i < NCATS; i++)
        if (strstr(g->cats, CATS[i])) g->cat_mask |= 1u << i;
    if (g->cat_mask == 0) g->cat_mask = 1u << (NCATS - 1);
}

/* Duplicate detection: returns 1 if a game with same normalised title exists */
static void norm_title(const char *in, char *out, int outsz) {
    int i = 0, o = 0, space = 1;
    while (in[i] && o < outsz - 1) {
        char c = in[i++];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c == ' ' || c == '\t') {
            if (!space && o > 0) { out[o++] = ' '; space = 1; }
        } else { out[o++] = c; space = 0; }
    }
    if (o > 0 && out[o-1] == ' ') o--;
    out[o] = 0;
}

static int is_duplicate_title(const char *title) {
    int i;
    char a[48], b[48];
    norm_title(title, a, sizeof a);
    for (i = 0; i < ngames; i++) {
        norm_title(games[i].title, b, sizeof b);
        if (strcmp(a, b) == 0) return 1;
    }
    return 0;
}

static void sanitize_field(char *s) {
    int i;
    for (i = 0; s[i]; i++) if (s[i] == '\\t' || s[i] == '\\n' || s[i] == '\\r') s[i] = ' ';
}

static int save_catalogue(void) {
    char path[300], tmp[320];
    FILE *f;
    int i;
    snprintf(path, sizeof path, "%scatalogue.tsv", base_dir);
    snprintf(tmp, sizeof tmp, "%scatalogue.tsv.tmp", base_dir);
    f = fopen(tmp, "wb");
    if (!f) return 0;
    fprintf(f, "id\\ttitle\\tcategories\\tlicence\\tfiletype\\tsize\\tdeveloper\\tversion\\tsource\\tproject_url\\tdownload_url\\tcover_path\\tdescription\\n");
    for (i = 0; i < ngames; i++) {
        Game g = games[i];
        sanitize_field(g.id); sanitize_field(g.title); sanitize_field(g.cats); sanitize_field(g.lic);
        sanitize_field(g.ftype); sanitize_field(g.developer); sanitize_field(g.version); sanitize_field(g.source);
        sanitize_field(g.project_url); sanitize_field(g.download_url); sanitize_field(g.cover_path); sanitize_field(g.desc);
        if (fprintf(f, "%s\\t%s\\t%s\\t%s\\t%s\\t%u\\t%s\\t%s\\t%s\\t%s\\t%s\\t%s\\t%s\\n",
                    g.id, g.title, g.cats, g.lic, g.ftype, g.size, g.developer, g.version, g.source,
                    g.project_url, g.download_url, g.cover_path, g.desc) < 0) {
            fclose(f); remove(tmp); return 0;
        }
    }
    if (fclose(f) != 0) { remove(tmp); return 0; }
    remove(path);
    if (rename(tmp, path) != 0) { remove(tmp); return 0; }
    return 1;
}

static int load_catalogue(void) {
    char path[300];
    FILE *f;
    long sz;
    size_t n;
    char *buf, *ln;
    int first = 1;

    snprintf(path, sizeof path, "%scatalogue.tsv", base_dir);
    f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return 0; }
    if (sz > MAX_TSV) sz = MAX_TSV;
    buf = (char *)malloc(sz + 1);
    if (!buf) { fclose(f); return 0; }
    n = fread(buf, 1, sz, f);
    fclose(f);
    buf[n] = 0;

    ln = buf;
    while (ln && *ln && ngames < MAX_GAMES) {
        char *nl = strchr(ln, '\n');
        size_t L;
        if (nl) *nl = 0;
        L = strlen(ln);
        if (L && ln[L - 1] == '\r') ln[L - 1] = 0;
        if (first) {
            first = 0; /* header row */
        } else if (ln[0]) {
            char *fld[16];
            int nf = 0;
            char *p = ln;
            fld[nf++] = p;
            int real_nf = 0;
            while (*p && nf < 16) {
                if (*p == '\t') { *p = 0; fld[nf++] = p + 1; }
                p++;
            }
            real_nf = nf;
            while (nf < 16) fld[nf++] = (char *)"";
            if (real_nf >= 13) {
                add_game(fld[0], fld[1], fld[2], fld[3], fld[4], (unsigned)strtoul(fld[5], NULL, 10), fld[12]);
                if (ngames > 0) {
                    Game *g = &games[ngames - 1];
                    copy(g->developer, sizeof g->developer, fld[6]);
                    copy(g->version, sizeof g->version, fld[7]);
                    copy(g->source, sizeof g->source, fld[8]);
                    copy(g->project_url, sizeof g->project_url, fld[9]);
                    copy(g->download_url, sizeof g->download_url, fld[10]);
                    copy(g->cover_path, sizeof g->cover_path, fld[11]);
                }
            } else {
                add_game(fld[0], fld[1], fld[2], fld[3], fld[4], (unsigned)strtoul(fld[5], NULL, 10), fld[9]);
            }
        }
        ln = nl ? nl + 1 : NULL;
    }
    free(buf);
    return ngames > 0;
}

static void load_demo(void) {
    using_demo = 1;
    add_game("demo1", "Space Blaster Zero", "Shooter", "mit", "zip", 3355443, "Fast bullet-hell space shooter. Demo entry shown because catalogue.tsv was not found next to EBOOT.PBP.");
    add_game("demo2", "Pocket Kart Racing", "Racing", "freeware", "zip", 8808038, "Drift around tiny tracks. Demo entry.");
    add_game("demo3", "Crypt Quest", "Adventure,RPG,Horror", "cc-by-4.0", "zip", 12000000, "Explore a haunted dungeon. Demo entry.");
    add_game("demo4", "Block Logic", "Puzzle", "gpl-3.0", "zip", 900000, "A relaxing falling-blocks puzzle. Demo entry.");
    add_game("demo5", "Tiny Tennis", "Sports", "cc0-1.0", "zip", 1500000, "Two-player pong-style tennis. Demo entry.");
}

static void count_cats(void) {
    int i, c;
    for (c = 0; c < NCATS; c++) cat_count[c] = 0;
    for (i = 0; i < ngames; i++)
        for (c = 0; c < NCATS; c++)
            if (games[i].cat_mask & (1u << c)) cat_count[c]++;
}

static char *istrstr(const char *hay, const char *needle) {
    if (!*needle) return (char *)hay;
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n && (*h == *n || (*h >= 'A' && *h <= 'Z' && *h + 32 == *n) || (*h >= 'a' && *h <= 'z' && *h - 32 == *n))) { h++; n++; }
        if (!*n) return (char *)hay;
    }
    return NULL;
}

static void rebuild(void) {
    int i;
    nvis = 0;
    for (i = 0; i < ngames; i++) {
        int ok = (mode == 0) || (mode == 1 && (games[i].cat_mask & (1u << cat_filter))) || (mode == 2 && games[i].fav);
        if (tab == T_SEARCH && search_len > 0) {
            /* case-insensitive search across fields */
            ok = ok && (istrstr(games[i].title, search_buf) || istrstr(games[i].desc, search_buf) ||
                        istrstr(games[i].developer, search_buf) || istrstr(games[i].cats, search_buf) ||
                        istrstr(games[i].source, search_buf));
        }
        if (ok) vis[nvis++] = i;
    }
    /* sort */
    for (i = 0; i < nvis - 1; i++) {
        int j;
        for (j = i + 1; j < nvis; j++) {
            int cmp = strcmp(games[vis[i]].title, games[vis[j]].title);
            if (sort_mode == 1) cmp = -cmp;
            if (cmp > 0) { int t = vis[i]; vis[i] = vis[j]; vis[j] = t; }
        }
    }
    if (sel >= nvis) sel = nvis ? nvis - 1 : 0;
    if (scroll > sel / 4) scroll = sel / 4;
}

/* ----------------------------------------------------- saved settings/favs */
static void save_favs(void) {
    char path[300];
    FILE *f;
    int i;
    snprintf(path, sizeof path, "%sfavs.txt", base_dir);
    f = fopen(path, "w");
    if (!f) return;
    for (i = 0; i < ngames; i++)
        if (games[i].fav) fprintf(f, "%s\n", games[i].id);
    fclose(f);
}

static void load_favs(void) {
    char path[300], ln[80];
    FILE *f;
    snprintf(path, sizeof path, "%sfavs.txt", base_dir);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(ln, sizeof ln, f)) {
        int i;
        ln[strcspn(ln, "\r\n")] = 0;
        for (i = 0; i < ngames; i++)
            if (strcmp(games[i].id, ln) == 0) games[i].fav = 1;
    }
    fclose(f);
}

static void save_settings(void) {
    char path[300];
    FILE *f;
    snprintf(path, sizeof path, "%ssettings.txt", base_dir);
    f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "theme=%d\n", theme_idx);
    fclose(f);
}

static void load_settings(void) {
    char path[300], ln[80];
    FILE *f;
    int v;
    snprintf(path, sizeof path, "%ssettings.txt", base_dir);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(ln, sizeof ln, f))
        if (sscanf(ln, "theme=%d", &v) == 1 && v >= 0 && v < 5) theme_idx = v;
    fclose(f);
}

static void remove_download(int idx) {
    int i;
    if (idx < 0 || idx >= ndlq || !dlq[idx].used) return;
    for (i = idx; i < ndlq - 1; i++) dlq[i] = dlq[i + 1];
    ndlq--;
    if (dl_sel >= ndlq) dl_sel = ndlq ? ndlq - 1 : 0;
}

static void retry_download(int idx) {
    if (idx < 0 || idx >= ndlq || !dlq[idx].used) return;
    if (dlq[idx].state != DL_FAILED && dlq[idx].state != DL_CANCELLED) return;
    dlq[idx].state = DL_QUEUED;
    dlq[idx].downloaded = 0;
    dlq[idx].total = 0;
    dlq[idx].error[0] = 0;
}

static void clear_completed(void) {
    int i = 0;
    while (i < ndlq) {
        if (dlq[i].used && dlq[i].state == DL_COMPLETED) {
            int j;
            for (j = i; j < ndlq - 1; j++) dlq[j] = dlq[j + 1];
            ndlq--;
        } else i++;
    }
    if (dl_sel >= ndlq) dl_sel = ndlq ? ndlq - 1 : 0;
}

static int enqueue_download(const char *id, const char *title, const char *url) {
    int i;
    if (!id || !id[0] || !title || !title[0]) return 0;
    for (i = 0; i < ndlq; i++)
        if (dlq[i].used && strcmp(dlq[i].id, id) == 0) return 0; /* duplicate */
    if (ndlq >= MAX_DOWNLOADS) return 0;
    memset(&dlq[ndlq], 0, sizeof(dlq[ndlq]));
    dlq[ndlq].used = 1;
    copy(dlq[ndlq].id, sizeof dlq[ndlq].id, id);
    copy(dlq[ndlq].title, sizeof dlq[ndlq].title, title);
    if (url) copy(dlq[ndlq].url, sizeof dlq[ndlq].url, url);
    dlq[ndlq].state = DL_QUEUED;
    ndlq++;
    return 1;
}

static int save_queue(void) {
    char path[300], tmp[320];
    FILE *f;
    int i;
    snprintf(path, sizeof path, "%sdownloads.txt", base_dir);
    snprintf(tmp, sizeof tmp, "%sdownloads.txt.tmp", base_dir);
    f = fopen(tmp, "wb");
    if (!f) return 0;
    for (i = 0; i < ndlq; i++) {
        if (!dlq[i].used) continue;
        /* sanitize fields in a temp copy */
    char sid[40], stitle[48], surl[128], sdest[128], serr[64];
    copy(sid, sizeof sid, dlq[i].id); copy(stitle, sizeof stitle, dlq[i].title);
    copy(surl, sizeof surl, dlq[i].url); copy(sdest, sizeof sdest, dlq[i].dest);
    copy(serr, sizeof serr, dlq[i].error);
    sanitize_field(sid); sanitize_field(stitle); sanitize_field(surl); sanitize_field(sdest); sanitize_field(serr);
    fprintf(f, "%s\\t%s\\t%s\\t%s\\t%d\\t%s\\n", sid, stitle, surl, sdest, (int)dlq[i].state, serr);
    }
    if (fclose(f) != 0) { remove(tmp); return 0; }
    remove(path);
    if (rename(tmp, path) != 0) { remove(tmp); return 0; }
    return 1;
}

static void load_queue(void) {
    char path[300], ln[512];
    FILE *f;
    snprintf(path, sizeof path, "%sdownloads.txt", base_dir);
    f = fopen(path, "rb");
    if (!f) return;
    while (fgets(ln, sizeof ln, f) && ndlq < MAX_DOWNLOADS) {
        char *fld[6];
        int nf = 0, i;
        char *p = ln;
        fld[0] = p;
        while (*p && nf < 6) { if (*p == '\\t') { *p = 0; fld[nf++] = p + 1; } p++; }
        while (nf < 6) fld[nf++] = (char *)"";
        /* strip newline */
        size_t L = strlen(fld[5]); if (L && fld[5][L-1] == '\\n') fld[5][L-1] = 0;
        int dup = 0, st;
        if (!fld[0][0] || !fld[1][0]) continue;
        for (i = 0; i < ndlq; i++) if (dlq[i].used && strcmp(dlq[i].id, fld[0]) == 0) { dup = 1; break; }
        if (dup) continue;
        st = atoi(fld[4]);
        if (st < 0 || st > DL_CANCELLED) st = DL_QUEUED;
        memset(&dlq[ndlq], 0, sizeof(dlq[ndlq]));
        dlq[ndlq].used = 1;
        copy(dlq[ndlq].id, sizeof dlq[ndlq].id, fld[0]);
        copy(dlq[ndlq].title, sizeof dlq[ndlq].title, fld[1]);
        copy(dlq[ndlq].url, sizeof dlq[ndlq].url, fld[2]);
        copy(dlq[ndlq].dest, sizeof dlq[ndlq].dest, fld[3]);
        dlq[ndlq].state = (DownloadState)st;
        if (dlq[ndlq].state == DL_CONNECTING || dlq[ndlq].state == DL_DOWNLOADING || dlq[ndlq].state == DL_VERIFYING)
            dlq[ndlq].state = DL_QUEUED;
        copy(dlq[ndlq].error, sizeof dlq[ndlq].error, fld[5]);
        ndlq++;
    }
    fclose(f);
}

static void set_status(const char *s) {
    copy(status, sizeof status, s);
    status_timer = 100;
}

/* ------------------------------------------------------------------ input */
static unsigned buttons = 0, prev_buttons = 0, pressed = 0;
static int rep[4];
static const unsigned dmask[4] = {PSP_CTRL_UP, PSP_CTRL_DOWN, PSP_CTRL_LEFT, PSP_CTRL_RIGHT};

static void read_input(void) {
    SceCtrlData pad;
    int i;
    sceCtrlPeekBufferPositive(&pad, 1);
    buttons = pad.Buttons;
    pressed = buttons & ~prev_buttons;
    prev_buttons = buttons;
    for (i = 0; i < 4; i++) {
        if (buttons & dmask[i]) {
            rep[i]++;
            if (rep[i] > 20 && rep[i] % 5 == 0) pressed |= dmask[i];
        } else {
            rep[i] = 0;
        }
    }
}

#define CONFIRM PSP_CTRL_CROSS
#define BACK PSP_CTRL_CIRCLE

static void on_tab_change(void) {
    view = 0;
    cat_browse = 0;
    sel = 0;
    scroll = 0;
    if (tab == T_SEARCH) { kb_mode = 0; }
    if (tab == T_FAV) mode = 2;
    else mode = 0;
    rebuild();
}

static void toggle_fav(int gi) {
    games[gi].fav = !games[gi].fav;
    save_favs();
    set_status(games[gi].fav ? "Added to favourites" : "Removed from favourites");
    rebuild();
}

static void grid_input(void) {
    if (nvis == 0) return;
    if ((pressed & PSP_CTRL_RIGHT) && sel < nvis - 1) sel++;
    if ((pressed & PSP_CTRL_LEFT) && sel > 0) sel--;
    if ((pressed & PSP_CTRL_DOWN) && sel + 4 < nvis) sel += 4;
    if ((pressed & PSP_CTRL_UP) && sel >= 4) sel -= 4;
    if (sel / 4 < scroll) scroll = sel / 4;
    if (sel / 4 > scroll + 1) scroll = sel / 4 - 1;
    if (pressed & CONFIRM) {
        detail_game = vis[sel];
        view = 1;
    }
    if (pressed & PSP_CTRL_SQUARE) toggle_fav(vis[sel]);
}

static void update(void) {
    read_input();
    if (pressed & PSP_CTRL_RTRIGGER) { tab = (tab + 1) % T_COUNT; on_tab_change(); }
    if (pressed & PSP_CTRL_LTRIGGER) { tab = (tab + T_COUNT - 1) % T_COUNT; on_tab_change(); }

    /* animate tab indicator */
    {
        int target = 72 + 56 * tab, d = target - ind_x;
        if (d > -2 && d < 2) ind_x = target;
        else ind_x += d / 4 + (d > 0 ? 1 : -1);
    }
    if (status_timer > 0) status_timer--;

    if (view == 1) { /* detail page */
        if (pressed & BACK) view = 0;
        if (pressed & PSP_CTRL_SQUARE) toggle_fav(detail_game);
        if (pressed & CONFIRM) {
            Game *g = &games[detail_game];
            if (g->download_url[0]) {
                if (enqueue_download(g->id, g->title, g->download_url)) {
                    if (save_queue()) set_status("Added to download queue");
                    else set_status("Added, but queue save failed");
                } else set_status("Already queued or queue full");
            } else {
                set_status("No download URL available");
            }
        }
        return;
    }

    switch (tab) {
    case T_LIB:
    case T_FAV:
        if (pressed & PSP_CTRL_TRIANGLE) { sort_mode ^= 1; rebuild(); set_status(sort_mode ? "Sort: Z-A" : "Sort: A-Z"); }
        grid_input();
        break;
    case T_SEARCH:
        if (kb_mode == 0) {
            if (pressed & PSP_CTRL_UP) { if (kb_row > 0) kb_row--; }
            if (pressed & PSP_CTRL_DOWN) { if (kb_row < 3) kb_row++; }
            if (pressed & PSP_CTRL_LEFT) { if (kb_col > 0) kb_col--; }
            if (pressed & PSP_CTRL_RIGHT) { if (kb_col < 10) kb_col++; }
            if (pressed & CONFIRM) {
                const char *k = KB_ROWS[kb_row][kb_col];
                if (!k) {}
                else if (strcmp(k, "SHF") == 0) kb_shift = !kb_shift;
                else if (strcmp(k, "SPC") == 0) { if (search_len < 63) { search_buf[search_len++] = ' '; search_buf[search_len] = 0; } }
                else if (strcmp(k, "BSP") == 0) { if (search_len > 0) search_buf[--search_len] = 0; }
                else if (strcmp(k, "CLR") == 0) { search_len = 0; search_buf[0] = 0; }
                else if (strcmp(k, "ENT") == 0) { kb_mode = 1; rebuild(); }
                else {
                    char ch = k[0];
                    if (!kb_shift) ch = ch + 32;
                    if (search_len < 63) { search_buf[search_len++] = ch; search_buf[search_len] = 0; }
                }
            }
            if (pressed & BACK) { kb_mode = 1; rebuild(); }
        } else {
            if (pressed & BACK) kb_mode = 0;
            grid_input();
        }
        break;
    case T_CAT:
        if (cat_browse) {
            if (pressed & BACK) { cat_browse = 0; mode = 0; rebuild(); }
            else grid_input();
        } else {
            if ((pressed & PSP_CTRL_DOWN) && cat_sel != 6 && cat_sel != 12) cat_sel++;
            if ((pressed & PSP_CTRL_UP) && cat_sel != 0 && cat_sel != 7) cat_sel--;
            if ((pressed & PSP_CTRL_RIGHT) && cat_sel < 6) cat_sel += 7;
            if ((pressed & PSP_CTRL_LEFT) && cat_sel >= 7) cat_sel -= 7;
            if (cat_sel > 12) cat_sel = 12;
            if (pressed & CONFIRM) {
                cat_filter = cat_sel;
                mode = 1;
                cat_browse = 1;
                sel = 0;
                scroll = 0;
                rebuild();
            }
        }
        break;
    case T_DOWN:
        if (ndlq > 0) {
            if (pressed & PSP_CTRL_DOWN && dl_sel < ndlq - 1) dl_sel++;
            if (pressed & PSP_CTRL_UP && dl_sel > 0) dl_sel--;
            if (pressed & CONFIRM) {
                if (dlq[dl_sel].state == DL_QUEUED) { remove_download(dl_sel); if (save_queue()) set_status("Removed from queue"); else set_status("Removed, save failed"); }
                else if (dlq[dl_sel].state == DL_FAILED || dlq[dl_sel].state == DL_CANCELLED) { retry_download(dl_sel); if (save_queue()) set_status("Queued for retry"); else set_status("Retry queued, save failed"); }
            }
            if (pressed & PSP_CTRL_SQUARE) { clear_completed(); if (save_queue()) set_status("Completed cleared"); else set_status("Cleared, save failed"); }
        }
        break;
    case T_SET:
        if ((pressed & PSP_CTRL_DOWN) && set_sel < 4) set_sel++;
        if ((pressed & PSP_CTRL_UP) && set_sel > 0) set_sel--;
        if (pressed & CONFIRM) {
            theme_idx = set_sel;
            save_settings();
            { char tbuf[64]; sprintf(tbuf, "Theme changed F:%d", frame); set_status(tbuf); }
        }
        if (pressed & PSP_CTRL_SQUARE) {
            if (!net_ready) { if (net_init()) set_status("Network initialised"); else set_status("Network init failed"); }
            else { net_connect_start(); set_status("Connecting..."); }
        }
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- drawing */
static void draw_background(void) {
    int y, i;
    for (y = 0; y < SCR_H; y++) rect(0, y, SCR_W, 1, mix(TH.bg1, TH.bg2, y * 255 / (SCR_H - 1)));
#if ANIM
    /* lightweight animated floating particles */
    for (i = 0; i < 18; i++) {
        int px = (i * 97 + frame * (1 + (i % 3))) % SCR_W;
        int py = (i * 53 + frame * (2 + (i % 2))) % SCR_H;
        unsigned pc = mix(TH.accent, TH.bg2, 180 + (i % 5) * 12);
        disc(px, py, 1 + (i % 2), pc);
    }
    /* subtle moving gradient band */
    {
        int band = (frame * 2) % SCR_W;
        for (i = 0; i < 60; i++) {
            int x = (band + i) % SCR_W;
            rect(x, 0, 1, SCR_H, mix(TH.bg1, TH.accent, 8));
        }
    }
#endif
}

static void draw_tabbar(void) {
    int i;
    rect(0, 0, SCR_W, 32, TH.bar);
    rect(0, 32, SCR_W, 1, mix(TH.bar, TH.accent, 90));
    rrect(ind_x - 21, 3, 42, 26, mix(TH.bar, TH.accent, 55));
    for (i = 0; i < T_COUNT; i++) icon(i, 72 + 56 * i, 15, i == tab ? TH.accent : TH.dim, TH.bar);
    rect(ind_x - 14, 28, 28, 3, TH.accent);
}

static void draw_cover(int x, int y, int w, int h, const Game *g) {
    unsigned hsh = 5381, c1, c2;
    const char *p;
    int j;
    char ini[3] = {0, 0, 0};
    for (p = g->title; *p; p++) hsh = hsh * 33 + (unsigned char)*p;
    c1 = PALETTE[hsh % 8];
    c2 = mix(c1, RGB(0, 0, 0), 190);
    for (j = 0; j < h; j++) rect(x, y + j, w, 1, mix(c1, c2, j * 255 / h));
    frame_rect(x, y, w, h, 1, mix(c1, RGB(255, 255, 255), 90));
    ini[0] = g->title[0] >= 'a' && g->title[0] <= 'z' ? g->title[0] - 32 : g->title[0];
    p = strchr(g->title, ' ');
    if (p && p[1]) ini[1] = p[1] >= 'a' && p[1] <= 'z' ? p[1] - 32 : p[1];
    text((x + w / 2 - 7) / 7, (y + h / 2 - 4) / 8, RGB(255, 255, 255), ini);
}

static int pulse(void) {
    int t = (frame * 6) & 511;
    return t > 255 ? 511 - t : t;
}

static const char *KB_ROWS[4][11] = {
    {"Q","W","E","R","T","Y","U","I","O","P",NULL},
    {"A","S","D","F","G","H","J","K","L",NULL,NULL},
    {"Z","X","C","V","B","N","M",NULL,NULL,NULL,NULL},
    {"SHF","SPC","BSP","CLR","ENT",NULL,NULL,NULL,NULL,NULL,NULL}
};

static void draw_keyboard(void) {
    int r, c;
    /* search text */
    rrect(14, 40, 452, 24, TH.panel);
    text(3, 6, TH.dim, "Query:");
    text(10, 6, TH.text, search_buf);
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 11; c++) {
            const char *k = KB_ROWS[r][c];
            int x, y, w = 38;
            if (!k) continue;
            if (r == 3) w = 80;
            x = 14 + c * 42;
            y = 72 + r * 46;
            if (r == 1) x += 21;
            if (r == 2) x += 42;
            if (r == 3) x = 14 + c * 92;
            rrect(x, y, w, 32, (kb_row==r && kb_col==c) ? mix(TH.panel, TH.accent, 120) : TH.panel);
            text((x/7)+1, (y/8)+1, (kb_row==r && kb_col==c) ? TH.accent : TH.text, k);
        }
    }
    text_center(32, TH.dim, "D-pad Move  X Select  O Back to results");
}

static void draw_grid(void) {
    int r, c;
    char hdr[64];
    if (mode == 1) sprintf(hdr, "%s - %d  [%s]", CATS[cat_filter], nvis, sort_mode ? "Z-A" : "A-Z");
    else if (mode == 2) sprintf(hdr, "Favourites - %d  [%s]", nvis, sort_mode ? "Z-A" : "A-Z");
    else sprintf(hdr, "Library - %d games  [%s]", nvis, sort_mode ? "Z-A" : "A-Z");
    text(2, 4, TH.dim, hdr);

    if (nvis == 0) {
        rrect(90, 90, 300, 90, TH.panel);
        text_center(13, TH.text, mode == 2 ? "No favourites yet" : "Nothing here yet");
        text_center(15, TH.dim, mode == 2 ? "Press Square on a game to add one" : "Add games with the catalogue tool");
        return;
    }
    for (r = scroll; r < scroll + 2; r++)
        for (c = 0; c < 4; c++) {
            int idx = r * 4 + c;
            int x = 14 + c * 112, y = 40 + (r - scroll) * 104;
            const Game *g;
            if (idx >= nvis) continue;
            g = &games[vis[idx]];
            rrect(x, y, 105, 98, TH.panel);
            draw_cover(x + 2, y + 2, 101, 76, g);
            text_trunc(x / 7, (y + 84) / 8, idx == sel ? TH.text : mix(TH.text, TH.dim, 80), g->title, 15);
            if (g->fav) disc(x + 94, y + 11, 4, TH.accent);
            if (idx == sel) {
                unsigned bc = mix(TH.accent, TH.text, pulse() / 2);
                frame_rect(x - 2, y - 2, 109, 102, 2, bc);
            }
        }
    /* scroll dots */
    if (nvis > 8) {
        int pages = (nvis + 3) / 4 - 1;
        int k;
        for (k = 0; k <= pages && k < 20; k++)
            rect(470, 44 + k * 8, 3, 6, k >= scroll && k < scroll + 2 ? TH.accent : TH.dim);
    }
}

static void draw_detail(void) {
    const Game *g = &games[detail_game];
    char buf[80], sz[24];
    rrect(6, 36, 468, 210, mix(TH.bar, TH.panel, 120));
    draw_cover(14, 44, 120, 170, g);
    text_trunc(22, 6, TH.accent, g->title, 45);
    sprintf(buf, "Category: %s", g->cats[0] ? g->cats : "Other");
    text_trunc(22, 8, TH.text, buf, 45);
    sprintf(buf, "Licence:  %s", g->lic);
    text_trunc(22, 9, TH.text, buf, 45);
    format_size(g->size, sz);
    sprintf(buf, "Type: %s    Size: %s", g->ftype, sz);
    text_trunc(22, 10, TH.text, buf, 45);
    sprintf(buf, "Developer: %s", g->developer[0] ? g->developer : "unknown");
    text_trunc(22, 11, TH.text, buf, 45);
    sprintf(buf, "Version:  %s", g->version[0] ? g->version : "unknown");
    text_trunc(22, 12, TH.text, buf, 45);
    sprintf(buf, "Source:   %s", g->source[0] ? g->source : "local");
    text_trunc(22, 13, TH.text, buf, 45);
    wrap_text(22, 15, 45, 4, mix(TH.text, TH.dim, 90), g->desc);
    /* buttons */
    rrect(154, 204, 147, 24, mix(TH.panel, TH.accent, 120));
    text(24, 26, TH.text, "X  Download");
    rrect(308, 204, 140, 24, g->fav ? mix(TH.panel, TH.accent, 200) : TH.panel);
    text(44, 26, TH.text, g->fav ? "[] Favourited" : "[] Favourite");
}

static void draw_catlist(void) {
    int i;
    text(2, 4, TH.dim, "Categories");
    for (i = 0; i < NCATS; i++) {
        int col = i / 7, row = i % 7;
        int x = col ? 245 : 14, y = 48 + row * 24;
        char buf[40];
        rrect(x, y - 5, 221, 21, i == cat_sel ? mix(TH.panel, TH.accent, 70) : TH.panel);
        sprintf(buf, "%s (%d)", CATS[i], cat_count[i]);
        text(x / 7 + 2, y / 8, i == cat_sel ? TH.text : mix(TH.text, TH.dim, 90), buf);
        if (i == cat_sel) frame_rect(x - 1, y - 6, 223, 23, 2, mix(TH.accent, TH.text, pulse() / 2));
    }
}

static void draw_stub(int ico, const char *l1, const char *l2, const char *l3) {
    rrect(90, 64, 300, 140, TH.panel);
    icon(ico, 240, 98, TH.accent, TH.panel);
    text_center(15, TH.text, l1);
    text_center(17, TH.dim, l2);
    text_center(19, TH.dim, l3);
}

static void draw_settings(void) {
    int i;
    char buf[64];
    text(2, 4, TH.dim, "Settings - Themes");
    for (i = 0; i < 5; i++) {
        int y = 56 + i * 24;
        rrect(14, y - 7, 214, 22, i == set_sel ? mix(TH.panel, TH.accent, 70) : TH.panel);
        rect(20, y - 3, 14, 14, THEMES[i].accent);
        rect(36, y - 3, 14, 14, THEMES[i].bg2);
        text(9, y / 8, TH.text, THEMES[i].name);
        if (i == theme_idx) text(25, y / 8, TH.accent, "ACTIVE");
        if (i == set_sel) frame_rect(13, y - 8, 216, 24, 2, mix(TH.accent, TH.text, pulse() / 2));
    }
    rrect(245, 49, 221, 120, TH.panel);
    text(36, 7, TH.accent, "PSP STORE");
    sprintf(buf, "Version %s", VERSION);
    text(36, 9, TH.text, buf);
    sprintf(buf, "Games loaded: %d", ngames);
    text(36, 11, TH.text, buf);
    text(36, 13, TH.dim, using_demo ? "Source: demo data" : "Source: catalogue.tsv");
    text(36, 15, TH.dim, "Sources (untested):");
    {
        int si;
        for (si = 0; si < (int)NSOURCES && si < 6; si++) {
            const char *st = sources[si].status == SRC_OK ? "OK" : sources[si].status == SRC_FAIL ? "FAIL" : sources[si].status == SRC_BLOCKED ? "BLOCKED" : "UNTESTED";
            text(36, 16 + si, TH.dim, sources[si].name);
            text(52, 16 + si, TH.accent, st);
        }
    }
    /* network status */
    {
        const char *ns = (net_state==0)?"Not initialised":(net_state==1)?"Disconnected":(net_state==2)?"Connecting":(net_state==3)?"Obtaining IP":(net_state==4)?"Connected":"Failed/Timed out";
        text(36, 23, TH.dim, "Network:");
        text(46, 23, TH.text, ns);
        if (net_state == 4) { text(36, 24, TH.dim, "IP:"); text(40, 24, TH.text, net_ip); }
        text(36, 25, TH.dim, "Square: connect");
    }
}

static void draw_hints(void) {
    const char *h = "L/R Tabs";
    rect(0, 252, SCR_W, 20, TH.bar);
    rect(0, 252, SCR_W, 1, mix(TH.bar, TH.accent, 60));
    if (view == 1) h = "L/R Tabs   X Download   [] Favourite   O Back";
    else if (tab == T_LIB || tab == T_FAV || (tab == T_CAT && cat_browse))
        h = tab == T_CAT ? "L/R Tabs   D-pad Move   X Open   [] Fav   O Back" : "L/R Tabs   D-pad Move   X Open   [] Favourite";
    else if (tab == T_CAT) h = "L/R Tabs   D-pad Move   X Browse";
    else if (tab == T_DOWN) h = "L/R Tabs   D-pad Move   X Remove/Retry   [] Clear completed";
    else if (tab == T_SET) h = "L/R Tabs   D-pad Move   X Apply theme";
    if (status_timer > 0) text_center(32, TH.accent, status);
    else text_center(32, TH.dim, h);
}

static void draw(void) {
    draw_background();
    draw_tabbar();
    switch (tab) {
    case T_LIB:
    case T_FAV:
        if (view) draw_detail(); else draw_grid();
        break;
    case T_CAT:
        if (view) draw_detail();
        else if (cat_browse) draw_grid();
        else draw_catlist();
        break;
    case T_SEARCH:
        text(2, 4, TH.dim, "Search");
        if (kb_mode == 0) draw_keyboard();
        else if (view) draw_detail(); else draw_grid();
        break;
    case T_DOWN: {
        int i, y = 40;
        text(2, 4, TH.dim, "Downloads");
        if (ndlq == 0) {
            text_center(13, TH.text, "Download queue is empty");
            text_center(15, TH.dim, "Press X on a game to queue");
        } else {
            for (i = 0; i < ndlq && i < 8; i++) {
                char buf[64];
                unsigned tc = (i == dl_sel) ? TH.accent : TH.text;
                if (!dlq[i].used) continue;
                if (i == dl_sel) frame_rect(10, y - 2, 460, 14, 1, TH.accent);
                sprintf(buf, "%s - %s", dlq[i].title, dl_state_name(dlq[i].state));
                text_trunc(2, y / 8, tc, buf, 60);
                if (dlq[i].state == DL_FAILED && dlq[i].error[0]) {
                    sprintf(buf, "  err: %s", dlq[i].error);
                    text_trunc(2, (y / 8) + 1, TH.dim, buf, 60);
                    y += 8;
                }
                y += 16;
            }
        }
        break;
    }
    case T_APPS:
    case T_MEDIA:
        if (view) draw_detail(); else draw_grid();
        break;
    case T_SET: draw_settings(); break;
    }
    draw_hints();
#if DIAG
    /* diagnostic markers */
    rect(0, 0, 8, 8, RGB(255, 0, 0));
    rect(SCR_W - 8, 0, 8, 8, RGB(0, 255, 0));
    rect(0, SCR_H - 8, 8, 8, RGB(0, 0, 255));
    rect(SCR_W - 8, SCR_H - 8, 8, 8, RGB(255, 255, 0));
    /* horizontal midline */
    rect(0, SCR_H / 2, SCR_W, 1, RGB(255, 255, 255));
    {
        char dbuf[64];
        sprintf(dbuf, "F:%d B:%d", frame, back);
        text(2, 1, RGB(255, 255, 255), dbuf);
    }
#endif
}

/* --------------------------------------------------------------- network (Stage 1, untested) */
static int net_init(void) {
    int ret;
    if (net_ready) return 1;
    if (sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON) < 0) return 0;
    if (sceUtilityLoadNetModule(PSP_NET_MODULE_INET) < 0) { sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON); return 0; }
    ret = sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000);
    if (ret < 0) { sceUtilityUnloadNetModule(PSP_NET_MODULE_INET); sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON); return 0; }
    ret = sceNetInetInit();
    if (ret < 0) { sceNetTerm(); sceUtilityUnloadNetModule(PSP_NET_MODULE_INET); sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON); return 0; }
    ret = sceNetResolverInit();
    if (ret < 0) { sceNetInetTerm(); sceNetTerm(); sceUtilityUnloadNetModule(PSP_NET_MODULE_INET); sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON); return 0; }
    ret = sceNetApctlInit(0x2000, 0x20);
    if (ret < 0) { sceNetResolverTerm(); sceNetInetTerm(); sceNetTerm(); sceUtilityUnloadNetModule(PSP_NET_MODULE_INET); sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON); return 0; }
    ret = sceHttpInit(0x20000);
    if (ret < 0) { sceNetApctlTerm(); sceNetResolverTerm(); sceNetInetTerm(); sceNetTerm(); sceUtilityUnloadNetModule(PSP_NET_MODULE_INET); sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON); return 0; }
    net_ready = 1;
    net_state = 1; /* disconnected */
    return 1;
}

/* Returns bytes read into buf, or negative on error. Caller provides buf/size. */
static int http_get(const char *url, char *buf, int bufsize) {
    int tid, cid, rid, read = 0, ret;
    if (!net_ready || !url || !buf || bufsize <= 0) return -1;
    tid = sceHttpCreateTemplate("PSPSTORE/0.2", 1, 1);
    if (tid < 0) return tid;
    cid = sceHttpCreateConnectionWithURL(tid, url, 0);
    if (cid < 0) { sceHttpDeleteTemplate(tid); return cid; }
    rid = sceHttpCreateRequestWithURL(cid, PSP_HTTP_METHOD_GET, url, 0);
    if (rid < 0) { sceHttpDeleteConnection(cid); sceHttpDeleteTemplate(tid); return rid; }
    ret = sceHttpSendRequest(rid, NULL, 0);
    if (ret < 0) { sceHttpDeleteRequest(rid); sceHttpDeleteConnection(cid); sceHttpDeleteTemplate(tid); return ret; }
    {
        int status = 0;
        sceHttpGetStatusCode(rid, &status);
        if (status < 200 || status >= 300) { sceHttpDeleteRequest(rid); sceHttpDeleteConnection(cid); sceHttpDeleteTemplate(tid); return -status; }
    }
    for (;;) {
        int n = sceHttpReadData(rid, buf + read, bufsize - read - 1);
        if (n < 0) { read = n; break; }
        if (n == 0) break;
        read += n;
        if (read >= bufsize - 1) break;
    }
    if (read >= 0) buf[read] = 0;
    sceHttpDeleteRequest(rid);
    sceHttpDeleteConnection(cid);
    sceHttpDeleteTemplate(tid);
    return read;
}

/* ---- Wi-Fi worker thread ---- */
static int net_connect_thread(SceSize args, void *argp) {
    int state = 0, timeout = 300; /* ~30s */
    (void)args; (void)argp;
    net_state = 2; /* connecting */
    if (sceNetApctlConnect(1) < 0) { net_state = 5; net_connecting = 0; return 0; }
    while (timeout-- > 0) {
        if (sceNetApctlGetState(&state) < 0) { net_state = 5; net_connecting = 0; return 0; }
        if (state == PSP_NET_APCTL_STATE_GETTING_IP) net_state = 3;
        else if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            SceNetApctlInfo info;
            memset(&info, 0, sizeof(info));
            if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) >= 0) copy(net_ip, sizeof net_ip, info.ip);
            net_state = 4;
            net_connecting = 0;
            return 0;
        } else if (state == PSP_NET_APCTL_STATE_DISCONNECTED) {
            /* still connecting */
        }
        sceKernelDelayThread(100000); /* 100ms */
    }
    net_state = 5; /* timeout */
    net_connecting = 0;
    return 0;
}

static void net_connect_start(void) {
    int thid;
    if (!net_ready || net_connecting) return;
    net_connecting = 1;
    net_state = 2;
    thid = sceKernelCreateThread("net_connect", net_connect_thread, 0x11, 0x1000, 0, 0);
    if (thid < 0) { net_state = 5; net_connecting = 0; return; }
    sceKernelStartThread(thid, 0, NULL);
}

/* ------------------------------------------------------------------- main */
static int exit_cb(int a1, int a2, void *common) {
    (void)a1; (void)a2; (void)common;
    running = 0;
    sceKernelExitGame();
    return 0;
}

static int cb_thread(SceSize args, void *argp) {
    int cbid;
    (void)args; (void)argp;
    cbid = sceKernelCreateCallback("Exit Callback", exit_cb, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void) {
    int thid = sceKernelCreateThread("update_thread", cb_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
}

int main(int argc, char **argv) {
    setup_callbacks();

    if (argc > 0 && argv && argv[0]) { /* use the folder EBOOT.PBP was launched from */
        char *slash;
        copy(base_dir, sizeof base_dir, argv[0]);
        slash = strrchr(base_dir, '/');
        if (slash) slash[1] = 0;
    }

    gfx_init();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);

    net_init();
    load_catalogue();
    load_favs();
    load_settings();
    load_queue();
    set_sel = theme_idx;
    count_cats();
    rebuild();

    while (running) {
        update();
        gfx_begin();
        draw();
        gfx_end();
        frame++;
#ifdef HOST_TEST
        if (frame > 600) break;
#endif
    }
    sceKernelExitGame();
    return 0;
}
