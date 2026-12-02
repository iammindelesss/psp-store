/*
 * PSP Store - online catalogue synchronisation (two-phase, atomic commit).
 *
 * Phase 1 (download) streams the PKGi CSV to a temporary file in bounded
 * chunks and counts records; any failure deletes the temporary file, leaving
 * the existing catalogue intact. Phase 2 (import) reads that file line by line
 * on the UI thread in bounded batches and feeds each record through the
 * existing catalogue_import_entry(), so validation, stable-id dedupe and
 * PSPCAT2 persistence are unchanged and no second database is created.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "catalogue/catalogue.h"
#include "network/network.h"
#include "network/http.h"
#include "network/catalogue_sync.h"

#define SYNC_LINE_MAX   512
#define SYNC_TIMEOUT_S  30

/* ---- small helpers ---- */
static void copy_field(char *dst, const char *src, int cap)
{
    int i = 0;
    if (cap <= 0)
        return;
    while (src[i] != 0 && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static int starts_with(const char *s, const char *prefix)
{
    while (*prefix) {
        if (*s != *prefix)
            return 0;
        s++;
        prefix++;
    }
    return 1;
}

/* FNV-1a, used to derive a stable id when the source contentid is empty. */
static uint32_t fnv1a(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

/* Split a line in place on commas. Returns the field count, or -1 if there
   are more than max fields. Empty fields are preserved. */
static int split_fields(char *line, char *fields[], int max)
{
    int n = 0;
    char *p = line;

    fields[n++] = p;
    while (*p) {
        if (*p == ',') {
            if (n >= max)
                return -1;
            *p = 0;
            fields[n++] = p + 1;
        }
        p++;
    }
    return n;
}

/* ---- per-line record handling ---- */
static void process_line(char *line, SyncStats *st)
{
    char *fields[8];
    int n;
    size_t len;
    int type;
    CatEntry e;

    len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' ' ||
                       line[len - 1] == '\t'))
        line[--len] = 0;
    if (len == 0)
        return;
    if (line[0] == '#')
        return;

    n = split_fields(line, fields, 8);
    if (n != 8) {
        st->rejected++;
        return;
    }

    /* fields: 0 contentid, 1 type, 2 name, 3 description, 4 rap,
               5 url, 6 size, 7 checksum */
    if (fields[2][0] == 0 || fields[5][0] == 0) {
        st->rejected++;
        return;
    }
    /* Legal homebrew only: the download URL must be http(s). */
    if (!starts_with(fields[5], "http://") &&
        !starts_with(fields[5], "https://")) {
        st->rejected++;
        return;
    }

    st->retrieved++;
    type = atoi(fields[1]);

    memset(&e, 0, sizeof e);
    if (fields[0][0] != 0)
        copy_field(e.id, fields[0], CAT_ID_LEN);
    else
        snprintf(e.id, CAT_ID_LEN, "hb%08x", (unsigned int)fnv1a(fields[5]));

    copy_field(e.title,        fields[2], CAT_TITLE_LEN);
    copy_field(e.desc,         fields[3], CAT_DESC_LEN);
    copy_field(e.download_url, fields[5], CAT_URL_LEN);
    copy_field(e.source,       "pspdev", CAT_SOURCE_LEN);
    e.size = (unsigned int)strtoul(fields[6], (char **)0, 10);

    switch (type) {
    case 1:   /* game */
        e.type = CAT_TYPE_GAME;
        copy_field(e.category, "Other", CAT_CATEGORY_LEN);
        break;
    case 7:   /* emulator */
        e.type = CAT_TYPE_EMULATOR;
        copy_field(e.category, "Emulators", CAT_CATEGORY_LEN);
        break;
    case 8:   /* application */
        e.type = CAT_TYPE_APP;
        copy_field(e.category, "Utilities", CAT_CATEGORY_LEN);
        break;
    default:  /* unknown / dlc / theme / psx / demo / update */
        e.type = CAT_TYPE_UTILITY;
        copy_field(e.category, "Utilities", CAT_CATEGORY_LEN);
        break;
    }

    {
        int r = catalogue_import_entry(&e);
        if (r == 0)
            st->added++;
        else if (r == 1)
            st->updated++;
        else
            st->rejected++;
    }
}

/* Read one logical line into buf (size n). Returns the length, or -1 at EOF.
   Over-long lines are truncated and the remainder discarded up to the newline. */
static int read_line(FILE *f, char *buf, int n)
{
    int c;
    int len = 0;
    int skip = 0;
    int got = 0;

    while ((c = fgetc(f)) != EOF) {
        got = 1;
        if (skip) {
            if (c == '\n')
                skip = 0;
            continue;
        }
        if (c == '\n')
            break;
        if (len < n - 1)
            buf[len++] = (char)c;
        else
            skip = 1;
    }
    if (!got)
        return -1;
    buf[len] = 0;
    return len;
}

/* ---- phase 1: download to a temporary file ---- */
typedef struct {
    FILE *f;
    int   lines;
} DlCtx;

static int on_write(const unsigned char *data, int len, void *vctx)
{
    DlCtx *c = (DlCtx *)vctx;
    int i;

    if (fwrite(data, 1, (size_t)len, c->f) != (size_t)len)
        return -1;
    for (i = 0; i < len; i++) {
        if (data[i] == '\n')
            c->lines++;
    }
    return 0;
}

int catalogue_sync_download(const char *url, const char *temp_path,
                            volatile int *cancel, int *retrieved_lines,
                            int *http_status,
                            SyncProgressFn prog, void *prog_ctx)
{
    FILE *f;
    DlCtx c;
    int r;

    if (retrieved_lines)
        *retrieved_lines = 0;
    if (http_status)
        *http_status = 0;
    if (!url || url[0] == 0 || !temp_path || temp_path[0] == 0)
        return -NET_ERR_HTTP;

    f = fopen(temp_path, "wb");
    if (!f)
        return -NET_ERR_HTTP;

    c.f = f;
    c.lines = 0;
    r = http_get(url, on_write, &c, SYNC_TIMEOUT_S, cancel, http_status,
                 (HttpProgressFn)prog, prog_ctx);
    if (r != 0) {
        fclose(f);
        remove(temp_path);
        return r;
    }
    if (fclose(f) != 0) {
        remove(temp_path);
        return -NET_ERR_HTTP;
    }
    if (retrieved_lines)
        *retrieved_lines = c.lines;
    return 0;
}

/* ---- phase 2: import from the temporary file (UI thread only) ---- */
static FILE *g_imp;

void catalogue_sync_close(void)
{
    if (g_imp) {
        fclose(g_imp);
        g_imp = NULL;
    }
}

void catalogue_sync_remove(const char *temp_path)
{
    if (temp_path && temp_path[0])
        remove(temp_path);
}

int catalogue_sync_import(const char *temp_path, int max_lines,
                          SyncStats *st, int *done, volatile int *cancel)
{
    char line[SYNC_LINE_MAX];
    int used = 0;

    if (done)
        *done = 0;
    if (!st || max_lines <= 0)
        return -NET_ERR_HTTP;

    if (!g_imp) {
        if (!temp_path || temp_path[0] == 0)
            return -NET_ERR_HTTP;
        g_imp = fopen(temp_path, "r");
        if (!g_imp)
            return -NET_ERR_HTTP;
    }

    while (used < max_lines) {
        int len;

        if (cancel && *cancel)
            return -NET_ERR_CANCELLED;

        len = read_line(g_imp, line, (int)sizeof line);
        if (len < 0) {
            catalogue_sync_close();
            if (done)
                *done = 1;
            return 0;
        }
        process_line(line, st);
        used++;
    }
    return 0;
}