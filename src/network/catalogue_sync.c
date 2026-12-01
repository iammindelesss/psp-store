/*
 * PSP Store - online catalogue synchronisation (PKGi CSV -> PSPCAT2).
 *
 * Parsing is incremental: the HTTP layer hands us bounded chunks which are
 * reassembled into single lines (max 512 bytes; over-long lines are discarded
 * to resynchronise on the next newline). Each complete line is split on commas
 * into exactly 8 fields, validated, mapped to a CatEntry and handed to the
 * existing catalogue_import_entry(), which performs stable-id dedupe and
 * persists through the PSPCAT2 store. No second database is introduced.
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

    copy_field(e.title,       fields[2], CAT_TITLE_LEN);
    copy_field(e.desc,        fields[3], CAT_DESC_LEN);
    copy_field(e.download_url, fields[5], CAT_URL_LEN);
    copy_field(e.source,      "pspdev", CAT_SOURCE_LEN);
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

/* ---- streaming line reassembler ---- */
typedef struct {
    char     line[SYNC_LINE_MAX];
    int      len;
    int      skip;        /* discard bytes until the next newline */
    SyncStats *stats;
} LineCtx;

static int on_chunk(const unsigned char *data, int len, void *vctx)
{
    LineCtx *c = (LineCtx *)vctx;
    int i;

    for (i = 0; i < len; i++) {
        unsigned char ch = data[i];

        if (c->skip) {
            if (ch == '\n')
                c->skip = 0;
            continue;
        }
        if (ch == '\n') {
            c->line[c->len] = 0;
            process_line(c->line, c->stats);
            c->len = 0;
        } else if (c->len < (int)sizeof(c->line) - 1) {
            c->line[c->len++] = (char)ch;
        } else {
            /* Over-long line: drop it and resynchronise on the newline. */
            c->skip = 1;
        }
    }
    return 0;
}

int catalogue_sync_refresh(const char *url, SyncStats *out, volatile int *cancel)
{
    LineCtx ctx;
    int r;

    if (!out)
        return -NET_ERR_HTTP;
    memset(out, 0, sizeof *out);
    if (!url || url[0] == 0)
        return -NET_ERR_HTTP;

    memset(&ctx, 0, sizeof ctx);
    ctx.stats = out;

    r = http_get(url, on_chunk, &ctx, SYNC_TIMEOUT_S, cancel,
                 &out->http_status);
    if (r != 0)
        return r;   /* catalogue untouched on transport/HTTP failure */

    /* Process a final line that arrived without a trailing newline. */
    if (!ctx.skip && ctx.len > 0) {
        ctx.line[ctx.len] = 0;
        process_line(ctx.line, out);
    }
    return 0;
}