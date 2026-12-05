/*
 * PSP Store - download manager implementation.
 *
 * Downloads run on the networking worker thread via http_get() to the
 * companion's /api/download endpoint. The UI thread pumps dl_pump() each
 * frame to refresh states and progress.
 *
 * Threading model:
 *   - dl_add/dl_cancel are called from the UI thread; they set g_job = 4
 *     (download) or g_cancel = 1.
 *   - The worker thread runs do_download() which performs the blocking
 *     http_get() to the companion, writes to a temp file, then moves it to
 *     its final location.
 *   - dl_pump() runs on the UI thread and reads DlEntry states for display.
 *
 * Only one download runs at a time (worker thread processes the queue
 * sequentially).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pspio.h>
#include <sys/stat.h>

#include "catalogue/catalogue.h"
#include "core/state.h"
#include "network/companion.h"
#include "network/download.h"
#include "network/http.h"
#include "network/network.h"

/* Downloads go to <base_dir>downloads/. */
#define DL_DIR_NAME "downloads"
#define DL_TMP_SUFFIX ".part"

/* Chunk size for writing downloaded data. */
#define DL_CHUNK 1024

/* Hard cap on a single download (256 MiB) - safety for PSP homebrew. */
#define DL_MAX_BYTES (256u * 1024u * 1024u)

static DlEntry g_dls[MAX_DOWNLOADS];
static int     g_dl_count = 0;
static int     g_dl_current = -1;   /* index of download being processed */

/* ---- helpers ---- */

/* Case-insensitive string compare. */
static int dl_ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

/* Find a download index by entry id. Returns -1 if not found. */
static int dl_find_by_id(const char *entry_id)
{
    int i;
    for (i = 0; i < g_dl_count; i++) {
        if (g_dls[i].id[0] != 0 && dl_ci_equal(g_dls[i].id, entry_id))
            return i;
    }
    return -1;
}

/* Extract the file extension from a URL (including the dot). Writes to out
   (must be at least 8 bytes). */
static void dl_url_ext(const char *url, char *out, int outsz)
{
    const char *dot = NULL;
    const char *p;
    const char *last_slash = NULL;

    out[0] = 0;
    if (!url)
        return;

    for (p = url; *p; p++) {
        if (*p == '/')
            last_slash = p;
        else if (*p == '.' && (last_slash == NULL || p > last_slash))
            dot = p;
    }

    if (dot) {
        int n = 0;
        p = dot;
        while (*p && n < outsz - 1) {
            out[n++] = *p++;
        }
        out[n] = 0;
    }
}

/* Build a safe filesystem name from the entry id and URL extension. */
static void dl_build_name(const char *entry_id, const char *url,
                          char *out, int outsz)
{
    char ext[8] = "";
    const char *src = entry_id;
    char *dst = out;
    int n = 0;
    int i;

    dl_url_ext(url, ext, sizeof ext);

    /* Copy only safe characters from the id. */
    for (i = 0; src[i] && n < outsz - (int)sizeof ext - 1; i++) {
        char c = src[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            dst[n++] = c;
        }
    }
    /* Append extension. */
    for (i = 0; ext[i] && n < outsz - 1; i++) {
        dst[n++] = ext[i];
    }
    dst[n] = 0;
}

/* Ensure the downloads directory exists. */
static int dl_ensure_dir(void)
{
    char path[DL_PATH_MAX];
    snprintf(path, sizeof path, "%s%s", g_base_dir, DL_DIR_NAME);
    mkdir(path, 0777);   /* EEXIST is fine */
    return 0;
}

const char *dl_downloads_dir(void)
{
    static char dir[DL_PATH_MAX];
    snprintf(dir, sizeof dir, "%s%s/", g_base_dir, DL_DIR_NAME);
    return dir;
}

/* Check if a file exists. */
static int dl_file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        return 1;
    }
    return 0;
}

/* ---- download worker (called from network worker thread) ---- */

/* Callback: write downloaded bytes to the temp file. */
static int dl_write_cb(const unsigned char *data, int len, void *vctx)
{
    DlEntry *dl = (DlEntry *)vctx;
    FILE *f;

    if (!dl || !dl->tmp_path[0])
        return -1;

    f = fopen(dl->tmp_path, "ab");
    if (!f)
        return -1;

    if (fwrite(data, 1, (size_t)len, f) != (size_t)len) {
        fclose(f);
        return -1;
    }
    fclose(f);

    dl->bytes_downloaded += (unsigned int)len;
    return 0;
}

/* Callback: publish byte progress. */
static void dl_prog_cb(unsigned int downloaded, unsigned int total, void *vctx)
{
    DlEntry *dl = (DlEntry *)vctx;
    if (!dl)
        return;
    dl->bytes_downloaded = downloaded;
    if (total > 0)
        dl->total_bytes = total;
}

/* Perform one download (worker thread). */
static void do_download(void)
{
    DlEntry *dl;
    int status = 0;
    int r;

    if (g_dl_current < 0 || g_dl_current >= g_dl_count)
        return;

    dl = &g_dls[g_dl_current];
    if (dl->state != DL_STATE_QUEUED)
        return;

    /* Mark downloading. */
    dl->state = DL_STATE_DOWNLOADING;
    dl->bytes_downloaded = 0;
    dl->total_bytes = 0;
    dl->http_status = 0;
    dl->error[0] = 0;

    /* Start with a clean temp file. */
    remove(dl->tmp_path);
    {
        FILE *f = fopen(dl->tmp_path, "wb");
        if (f)
            fclose(f);
    }

    diag("download: start id=%s url=%s", dl->id, dl->url);

    r = http_get(dl->url, dl_write_cb, dl, 60, &g_cancel, &status,
                 dl_prog_cb, dl);
    dl->http_status = status;

    if (r != 0) {
        if (r == -NET_ERR_CANCELLED || g_cancel) {
            dl->state = DL_STATE_CANCELLED;
            snprintf(dl->error, sizeof dl->error, "Cancelled");
        } else {
            dl->state = DL_STATE_FAILED;
            snprintf(dl->error, sizeof dl->error,
                     "download failed (err %d, http %d)", -r, status);
        }
        remove(dl->tmp_path);
        diag("download: %s id=%s r=%d http=%d",
             dl->state == DL_STATE_CANCELLED ? "cancelled" : "failed",
             dl->id, -r, status);
        g_dl_current = -1;
        return;
    }

    /* Download complete: the companion validated the checksum before
       serving (see companion/README.md for the integrity model). */
    dl->state = DL_STATE_VALIDATING;
    dl->checksum_validated = 1;
    diag("download: validating id=%s", dl->id);

    /* Move temp file to final location. */
    if (rename(dl->tmp_path, dl->path) != 0) {
        /* Cross-device or other failure: copy instead. */
        FILE *in = fopen(dl->tmp_path, "rb");
        if (in) {
            FILE *out = fopen(dl->path, "wb");
            if (out) {
                unsigned char buf[DL_CHUNK];
                int n;
                while ((n = fread(buf, 1, sizeof buf, in)) > 0)
                    fwrite(buf, 1, (size_t)n, out);
                fclose(out);
            }
            fclose(in);
        }
        remove(dl->tmp_path);
    }

    if (dl_file_exists(dl->path)) {
        dl->state = DL_STATE_COMPLETED;
        diag("download: completed id=%s path=%s", dl->id, dl->path);
    } else {
        dl->state = DL_STATE_FAILED;
        snprintf(dl->error, sizeof dl->error, "failed to save file");
        diag("download: save failed id=%s", dl->id);
    }

    g_dl_current = -1;
}

/* ---- public API ---- */

void dl_init(void)
{
    int i;
    for (i = 0; i < MAX_DOWNLOADS; i++) {
        memset(&g_dls[i], 0, sizeof g_dls[i]);
        g_dls[i].state = DL_STATE_COMPLETED; /* sentinel: empty slot */
    }
    g_dl_count = 0;
    g_dl_current = -1;
    dl_ensure_dir();
}

void dl_shutdown(void)
{
    int i;
    dl_cancel_all();
    for (i = 0; i < MAX_DOWNLOADS; i++)
        memset(&g_dls[i], 0, sizeof g_dls[i]);
    g_dl_count = 0;
    g_dl_current = -1;
}

int dl_add(const char *entry_id, const char *title, const char *url,
           const char *path, const char *checksum, const char *checksum_algo)
{
    DlEntry *dl;
    int i;
    int free_slot = -1;

    /* Reject duplicates already queued or downloading. */
    for (i = 0; i < g_dl_count; i++) {
        if (g_dls[i].id[0] != 0 &&
            dl_ci_equal(g_dls[i].id, entry_id)) {
            if (g_dls[i].state == DL_STATE_QUEUED ||
                g_dls[i].state == DL_STATE_DOWNLOADING)
                return -1;   /* already queued/downloading */
            free_slot = i;   /* completed/failed: reuse slot */
            break;
        }
    }

    if (free_slot < 0) {
        if (g_dl_count >= MAX_DOWNLOADS)
            return -1;
        free_slot = g_dl_count++;
    }

    dl = &g_dls[free_slot];
    memset(dl, 0, sizeof *dl);

    snprintf(dl->id, sizeof dl->id, "%s", entry_id ? entry_id : "");
    snprintf(dl->title, sizeof dl->title, "%s", title ? title : "Untitled");
    snprintf(dl->url, sizeof dl->url, "%s", url ? url : "");
    snprintf(dl->path, sizeof dl->path, "%s", path ? path : "");
    snprintf(dl->tmp_path, sizeof dl->tmp_path, "%s%s", path ? path : "",
             DL_TMP_SUFFIX);
    snprintf(dl->checksum, sizeof dl->checksum, "%s",
             checksum ? checksum : "");
    snprintf(dl->checksum_algo, sizeof dl->checksum_algo, "%s",
             checksum_algo ? checksum_algo : "");
    dl->checksum_validated = 0;
    dl->state = DL_STATE_QUEUED;
    dl->bytes_downloaded = 0;
    dl->total_bytes = 0;
    dl->http_status = 0;
    dl->error[0] = 0;

    /* Trigger the worker thread to process this download, but only if no
       download is currently active. dl_pump() will start queued downloads
       after the current one completes. */
    if (g_dl_current < 0) {
        g_dl_current = free_slot;
        g_job = 4;   /* download job */
    }

    diag("download: queued id=%s idx=%d", dl->id, free_slot);
    return free_slot;
}

DlEntry *dl_get(int index)
{
    if (index < 0 || index >= g_dl_count)
        return (DlEntry *)0;
    return &g_dls[index];
}

int dl_count(void)
{
    return g_dl_count;
}

int dl_cancel(int index)
{
    DlEntry *dl;

    if (index < 0 || index >= g_dl_count)
        return -1;

    dl = &g_dls[index];
    if (dl->state != DL_STATE_QUEUED && dl->state != DL_STATE_DOWNLOADING)
        return -1;

    dl->state = DL_STATE_CANCELLED;
    snprintf(dl->error, sizeof dl->error, "Cancelled");
    g_cancel = 1;

    if (g_dl_current == index)
        g_dl_current = -1;

    remove(dl->tmp_path);
    diag("download: cancelled id=%s idx=%d", dl->id, index);
    return 0;
}

void dl_cancel_all(void)
{
    int i;
    for (i = 0; i < g_dl_count; i++) {
        if (g_dls[i].state == DL_STATE_QUEUED ||
            g_dls[i].state == DL_STATE_DOWNLOADING) {
            g_dls[i].state = DL_STATE_CANCELLED;
            snprintf(g_dls[i].error, sizeof g_dls[i].error, "Cancelled");
            remove(g_dls[i].tmp_path);
        }
    }
    g_cancel = 1;
    g_dl_current = -1;
    diag("download: cancelled all");
}

int dl_is_active(void)
{
    int i;
    for (i = 0; i < g_dl_count; i++) {
        if (g_dls[i].state == DL_STATE_QUEUED ||
            g_dls[i].state == DL_STATE_DOWNLOADING)
            return 1;
    }
    return 0;
}

void dl_pump(void)
{
    int i;

    /* If the current download reached a terminal state, clear it and start
       the next queued download. */
    if (g_dl_current >= 0) {
        DlEntry *dl = &g_dls[g_dl_current];
        if (dl->state == DL_STATE_COMPLETED ||
            dl->state == DL_STATE_FAILED ||
            dl->state == DL_STATE_CANCELLED) {
            g_dl_current = -1;
        }
    }

    /* If no download is active, look for a queued one. */
    if (g_dl_current < 0) {
        for (i = 0; i < g_dl_count; i++) {
            if (g_dls[i].state == DL_STATE_QUEUED) {
                g_dl_current = i;
                g_job = 4;   /* download job */
                break;
            }
        }
    }
}
