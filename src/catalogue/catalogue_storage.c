/*
 * PSP Store - low-level disk store for catalogue records.
 *
 * Fixed-size records, explicit little-endian packing, atomic writes. The file
 * is opened lazily and kept open for the session; all mutations are flushed so
 * a crash cannot leave a half-written record (the temp+rename path is used for
 * removals, which rewrite the file).
 */
#include <stdio.h>
#include <string.h>

#include "catalogue/catalogue.h"
#include "catalogue/catalogue_storage.h"

/* Record field offsets. */
enum {
    OFF_ID     = 0,
    OFF_TITLE  = OFF_ID     + CAT_ID_LEN,       /* 40  */
    OFF_DESC   = OFF_TITLE  + CAT_TITLE_LEN,    /* 88  */
    OFF_DEV    = OFF_DESC   + CAT_DESC_LEN,     /* 288 */
    OFF_VER    = OFF_DEV    + CAT_DEV_LEN,      /* 328 */
    OFF_CAT    = OFF_VER    + CAT_VERSION_LEN,  /* 344 */
    OFF_SRC    = OFF_CAT    + CAT_CATEGORY_LEN, /* 376 */
    OFF_URL    = OFF_SRC    + CAT_SOURCE_LEN,   /* 400 */
    OFF_ART    = OFF_URL    + CAT_URL_LEN,      /* 528 */
    OFF_SIZE   = OFF_ART    + CAT_ART_LEN,      /* 656 */
    OFF_TYPE   = OFF_SIZE   + 4,                /* 660 */
    OFF_FLAGS  = OFF_TYPE   + 1,                /* 661 */
    OFF_RESERVED = OFF_FLAGS + 1,               /* 662 */
    OFF_END    = OFF_RESERVED + 2               /* 664 */
};

#define FLAG_INSTALLED 0x01
#define FLAG_FAVOURITE 0x02

static const char CAT_MAGIC[8] = { 'P','S','P','C','A','T','2','\0' };

static FILE *g_fp;
static int   g_writable;
static int   g_count;
static int   g_open;
static char  g_base[256];
static char  g_path[300];

/* ---- little-endian helpers ---- */
static void put_u32(unsigned char *b, int off, unsigned int v)
{
    b[off + 0] = (unsigned char)(v & 0xFF);
    b[off + 1] = (unsigned char)((v >> 8) & 0xFF);
    b[off + 2] = (unsigned char)((v >> 16) & 0xFF);
    b[off + 3] = (unsigned char)((v >> 24) & 0xFF);
}

static unsigned int get_u32(const unsigned char *b, int off)
{
    return (unsigned int)b[off + 0] |
           ((unsigned int)b[off + 1] << 8) |
           ((unsigned int)b[off + 2] << 16) |
           ((unsigned int)b[off + 3] << 24);
}

static void copy_field(unsigned char *dst, const char *src, int cap)
{
    int n = 0;
    memset(dst, 0, (size_t)cap);
    if (src) {
        while (n < cap - 1 && src[n] != 0) {
            dst[n] = (unsigned char)src[n];
            n++;
        }
    }
}

static void extract_field(char *dst, const unsigned char *src, int cap)
{
    memcpy(dst, src, (size_t)cap);
    dst[cap - 1] = 0;
}

/* ---- record (de)serialisation ---- */
int cat_record_pack(const CatEntry *e, unsigned char *buf, int bufsz)
{
    unsigned int flags = 0;

    if (!e || !buf || bufsz < CAT_RECORD_SIZE)
        return -1;

    memset(buf, 0, (size_t)CAT_RECORD_SIZE);
    copy_field(buf + OFF_ID,    e->id,           CAT_ID_LEN);
    copy_field(buf + OFF_TITLE, e->title,        CAT_TITLE_LEN);
    copy_field(buf + OFF_DESC,  e->desc,         CAT_DESC_LEN);
    copy_field(buf + OFF_DEV,   e->developer,    CAT_DEV_LEN);
    copy_field(buf + OFF_VER,   e->version,      CAT_VERSION_LEN);
    copy_field(buf + OFF_CAT,   e->category,     CAT_CATEGORY_LEN);
    copy_field(buf + OFF_SRC,   e->source,       CAT_SOURCE_LEN);
    copy_field(buf + OFF_URL,   e->download_url, CAT_URL_LEN);
    copy_field(buf + OFF_ART,   e->artwork,      CAT_ART_LEN);

    put_u32(buf, OFF_SIZE, e->size);
    buf[OFF_TYPE] = (unsigned char)e->type;
    if (e->installed) flags |= FLAG_INSTALLED;
    if (e->favourite) flags |= FLAG_FAVOURITE;
    buf[OFF_FLAGS] = (unsigned char)flags;
    return 0;
}

int cat_record_unpack(const unsigned char *buf, int bufsz, CatEntry *out)
{
    unsigned int flags;

    if (!buf || !out || bufsz < CAT_RECORD_SIZE)
        return -1;

    memset(out, 0, sizeof *out);
    extract_field(out->id,           buf + OFF_ID,    CAT_ID_LEN);
    extract_field(out->title,        buf + OFF_TITLE, CAT_TITLE_LEN);
    extract_field(out->desc,         buf + OFF_DESC,  CAT_DESC_LEN);
    extract_field(out->developer,    buf + OFF_DEV,   CAT_DEV_LEN);
    extract_field(out->version,      buf + OFF_VER,   CAT_VERSION_LEN);
    extract_field(out->category,     buf + OFF_CAT,   CAT_CATEGORY_LEN);
    extract_field(out->source,       buf + OFF_SRC,   CAT_SOURCE_LEN);
    extract_field(out->download_url, buf + OFF_URL,   CAT_URL_LEN);
    extract_field(out->artwork,      buf + OFF_ART,   CAT_ART_LEN);

    out->size = get_u32(buf, OFF_SIZE);
    out->type = (CatEntryType)buf[OFF_TYPE];
    flags = buf[OFF_FLAGS];
    out->installed = (flags & FLAG_INSTALLED) ? 1 : 0;
    out->favourite = (flags & FLAG_FAVOURITE) ? 1 : 0;
    return 0;
}

/* ---- header ---- */
static void pack_header(unsigned char *buf, unsigned int count)
{
    memset(buf, 0, (size_t)CAT_HEADER_SIZE);
    memcpy(buf, CAT_MAGIC, 8);
    put_u32(buf, 8, CAT_CACHE_VERSION);
    put_u32(buf, 12, count);
    put_u32(buf, 16, (unsigned int)CAT_RECORD_SIZE);
}

static int write_header(FILE *f, unsigned int count)
{
    unsigned char hdr[CAT_HEADER_SIZE];
    pack_header(hdr, count);
    if (fseek(f, 0, SEEK_SET) != 0)
        return -1;
    if (fwrite(hdr, 1, sizeof hdr, f) != sizeof hdr)
        return -1;
    return 0;
}

static void build_path(const char *base_dir, const char *name)
{
    if (!base_dir)
        base_dir = "";
    snprintf(g_path, sizeof g_path, "%s%s", base_dir, name);
}

/* ---- lifecycle ---- */
int catstore_open(const char *base_dir)
{
    unsigned char hdr[CAT_HEADER_SIZE];
    unsigned int count, version, recsize;
    long fsize, expected;
    FILE *f;

    catstore_close();

    if (base_dir) {
        snprintf(g_base, sizeof g_base, "%s", base_dir);
    } else {
        g_base[0] = 0;
    }
    build_path(g_base, CAT_CACHE_FILE);

    g_count = 0;
    g_open = 0;
    g_writable = 0;

    f = fopen(g_path, "rb");
    if (!f)
        return 0;              /* no cache yet -> empty catalogue */

    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr) {
        fclose(f);
        return -1;             /* truncated header */
    }
    if (memcmp(hdr, CAT_MAGIC, 8) != 0) {
        fclose(f);
        return -1;
    }
    version = get_u32(hdr, 8);
    count   = get_u32(hdr, 12);
    recsize = get_u32(hdr, 16);
    if (version != CAT_CACHE_VERSION || recsize != (unsigned int)CAT_RECORD_SIZE) {
        fclose(f);
        return -1;             /* unsupported version / layout */
    }

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    fsize = ftell(f);
    expected = (long)CAT_HEADER_SIZE + (long)count * (long)CAT_RECORD_SIZE;
    if (fsize < expected) {
        fclose(f);
        return -1;             /* truncated -> corrupt */
    }
    /* fsize > expected is tolerated: a previous failed append may have left
       trailing bytes, which the next append overwrites. */
    fclose(f);

    g_count = (int)count;
    g_open = 1;

    g_fp = fopen(g_path, "r+b");
    if (g_fp) {
        g_writable = 1;
    } else {
        g_fp = fopen(g_path, "rb");   /* read-only fallback */
        if (!g_fp) {
            g_open = 0;
            return -1;
        }
    }
    return 0;
}

void catstore_close(void)
{
    if (g_fp) {
        fclose(g_fp);
        g_fp = NULL;
    }
    g_writable = 0;
    g_count = 0;
    g_open = 0;
}

int catstore_count(void)
{
    return g_open ? g_count : 0;
}

int catstore_read(int index, CatEntry *out)
{
    unsigned char rec[CAT_RECORD_SIZE];

    if (!g_open || !g_fp || !out || index < 0 || index >= g_count)
        return -1;
    if (fseek(g_fp, (long)CAT_HEADER_SIZE + (long)index * CAT_RECORD_SIZE, SEEK_SET) != 0)
        return -1;
    if (fread(rec, 1, sizeof rec, g_fp) != sizeof rec)
        return -1;
    return cat_record_unpack(rec, sizeof rec, out);
}

int catstore_append(const CatEntry *e)
{
    unsigned char rec[CAT_RECORD_SIZE];

    if (!e)
        return -1;

    if (!g_open) {
        g_fp = fopen(g_path, "w+b");
        if (!g_fp)
            return -1;
        g_open = 1;
        g_writable = 1;
        g_count = 0;
        if (write_header(g_fp, 0) != 0) {
            fclose(g_fp);
            g_fp = NULL;
            g_open = 0;
            return -1;
        }
    }
    if (!g_writable) {
        fclose(g_fp);
        g_fp = fopen(g_path, "r+b");
        if (!g_fp)
            return -1;
        g_writable = 1;
    }

    if (cat_record_pack(e, rec, sizeof rec) != 0)
        return -1;
    /* Append at the logical end (header + count*record), overwriting any
       trailing bytes left by a previous failed append. */
    if (fseek(g_fp, (long)CAT_HEADER_SIZE + (long)g_count * CAT_RECORD_SIZE, SEEK_SET) != 0)
        return -1;
    if (fwrite(rec, 1, sizeof rec, g_fp) != sizeof rec)
        return -1;
    g_count++;
    if (write_header(g_fp, (unsigned int)g_count) != 0)
        return -1;
    if (fflush(g_fp) != 0)
        return -1;
    return g_count - 1;
}

int catstore_remove(int index)
{
    char tmp[300];
    FILE *in;
    FILE *out;
    int i;

    if (!g_open || index < 0 || index >= g_count)
        return -1;

    snprintf(tmp, sizeof tmp, "%s%s", g_base, CAT_CACHE_TMP);
    out = fopen(tmp, "w+b");
    if (!out)
        return -1;

    in = g_fp;
    if (write_header(out, (unsigned int)(g_count - 1)) != 0) {
        fclose(out);
        remove(tmp);
        return -1;
    }

    for (i = 0; i < g_count; i++) {
        unsigned char rec[CAT_RECORD_SIZE];
        if (fseek(in, (long)CAT_HEADER_SIZE + (long)i * CAT_RECORD_SIZE, SEEK_SET) != 0)
            goto fail;
        if (fread(rec, 1, sizeof rec, in) != sizeof rec)
            goto fail;
        if (i == index)
            continue;
        if (fwrite(rec, 1, sizeof rec, out) != sizeof rec)
            goto fail;
    }

    if (fclose(out) != 0) {
        out = NULL;
        goto fail;
    }
    out = NULL;

    fclose(g_fp);
    g_fp = NULL;
    remove(g_path);
    if (rename(tmp, g_path) != 0) {
        g_fp = fopen(g_path, "r+b");
        return -1;
    }
    g_count--;
    g_fp = fopen(g_path, "r+b");
    if (!g_fp)
        g_fp = fopen(g_path, "rb");
    return 0;

fail:
    if (out)
        fclose(out);
    remove(tmp);
    return -1;
}

int catstore_write_record(int index, const CatEntry *e)
{
    unsigned char rec[CAT_RECORD_SIZE];

    if (!g_open || !g_fp || !g_writable || index < 0 || index >= g_count)
        return -1;
    if (cat_record_pack(e, rec, sizeof rec) != 0)
        return -1;
    if (fseek(g_fp, (long)CAT_HEADER_SIZE + (long)index * CAT_RECORD_SIZE, SEEK_SET) != 0)
        return -1;
    if (fwrite(rec, 1, sizeof rec, g_fp) != sizeof rec)
        return -1;
    if (fflush(g_fp) != 0)
        return -1;
    return 0;
}

int catstore_clear(void)
{
    if (!g_open) {
        g_fp = fopen(g_path, "w+b");
        if (!g_fp)
            return -1;
        g_open = 1;
        g_writable = 1;
    } else if (!g_writable) {
        fclose(g_fp);
        g_fp = fopen(g_path, "w+b");
        if (!g_fp)
            return -1;
        g_writable = 1;
    } else {
        g_fp = freopen(g_path, "w+b", g_fp);
        if (!g_fp)
            return -1;
    }
    g_count = 0;
    if (write_header(g_fp, 0) != 0)
        return -1;
    if (fflush(g_fp) != 0)
        return -1;
    return 0;
}

int catstore_flush(void)
{
    if (g_fp && fflush(g_fp) != 0)
        return -1;
    return 0;
}

/* Drop the tail of the store back to count records. Appends only ever add
   records at the logical end, so rewriting the header with a smaller count
   restores the catalogue to an earlier state (used to roll back a cancelled
   import). Bytes left beyond the new end are tolerated by catstore_open and
   overwritten by the next append. */
int catstore_truncate(int count)
{
    if (!g_open || count < 0 || count > g_count)
        return -1;
    if (count == g_count)
        return 0;
    if (!g_writable) {
        fclose(g_fp);
        g_fp = fopen(g_path, "r+b");
        if (!g_fp)
            g_fp = fopen(g_path, "rb");
        if (!g_fp)
            return -1;
        g_writable = 1;
    }
    g_count = count;
    if (write_header(g_fp, (unsigned int)g_count) != 0)
        return -1;
    if (fflush(g_fp) != 0)
        return -1;
    return 0;
}