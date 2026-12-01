/*
 * PSP Store - persistent catalogue metadata cache.
 */
#include <stdio.h>
#include <string.h>

#include "catalogue/catalogue.h"
#include "catalogue/catalogue_storage.h"

#define CAT_CACHE_FILE   "catalogue.cst"
#define CAT_CACHE_TMP    "catalogue.cst.tmp"
#define CAT_CACHE_VERSION 1u

/* 8-byte magic (includes trailing NUL) + version + count. */
typedef struct {
    char         magic[8];
    unsigned int version;
    unsigned int count;
} CatCacheHeader;

static const char CAT_CACHE_MAGIC[8] = { 'P','S','P','C','A','T','1','\0' };

static void build_path(char *dst, size_t dstsz, const char *base_dir, const char *name)
{
    if (!base_dir)
        base_dir = "";
    snprintf(dst, dstsz, "%s%s", base_dir, name);
}

int catalogue_save(const char *base_dir)
{
    char tmp[300];
    char final[300];
    CatCacheHeader hdr;
    FILE *f;
    int ok = 0;

    build_path(tmp, sizeof tmp, base_dir, CAT_CACHE_TMP);
    build_path(final, sizeof final, base_dir, CAT_CACHE_FILE);

    f = fopen(tmp, "wb");
    if (!f)
        return -1;

    memcpy(hdr.magic, CAT_CACHE_MAGIC, 8);
    hdr.version = CAT_CACHE_VERSION;
    hdr.count = (unsigned int)catalogue_count();
    if (hdr.count > (unsigned int)CAT_MAX_ENTRIES) {
        fclose(f);
        remove(tmp);
        return -1;
    }

    if (fwrite(&hdr, sizeof hdr, 1, f) != 1)
        goto done;
    if (hdr.count > 0) {
        if (fwrite(catalogue_get(0), sizeof(CatEntry), hdr.count, f) != hdr.count)
            goto done;
    }
    ok = 1;

done:
    if (fclose(f) != 0)
        ok = 0;
    if (!ok) {
        remove(tmp);       /* leave any existing valid cache untouched */
        return -1;
    }

    /* Atomically replace the previous cache. */
    remove(final);
    if (rename(tmp, final) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

int catalogue_load(const char *base_dir)
{
    char path[300];
    CatCacheHeader hdr;
    FILE *f;
    unsigned int i;

    build_path(path, sizeof path, base_dir, CAT_CACHE_FILE);
    f = fopen(path, "rb");
    if (!f)
        return 0;          /* missing cache -> empty catalogue, not an error */

    if (fread(&hdr, sizeof hdr, 1, f) != 1) {
        fclose(f);
        catalogue_clear();
        return -1;
    }

    if (memcmp(hdr.magic, CAT_CACHE_MAGIC, 8) != 0 ||
        hdr.version != CAT_CACHE_VERSION ||
        hdr.count > (unsigned int)CAT_MAX_ENTRIES) {
        fclose(f);
        catalogue_clear(); /* reject; do not modify the file */
        return -1;
    }

    for (i = 0; i < hdr.count; i++) {
        CatEntry e;
        if (fread(&e, sizeof e, 1, f) != 1) {
            fclose(f);
            catalogue_clear();
            return -1;
        }
        /* Field validation: strings must be terminated, type in range. */
        e.id[CAT_ID_LEN - 1] = 0;
        e.title[CAT_TITLE_LEN - 1] = 0;
        e.desc[CAT_DESC_LEN - 1] = 0;
        e.developer[CAT_DEV_LEN - 1] = 0;
        e.version[CAT_VERSION_LEN - 1] = 0;
        e.category[CAT_CATEGORY_LEN - 1] = 0;
        e.source[CAT_SOURCE_LEN - 1] = 0;
        e.download_url[CAT_URL_LEN - 1] = 0;
        e.artwork[CAT_ART_LEN - 1] = 0;
        if (e.id[0] == 0 || (int)e.type < 0 || (int)e.type >= (int)CAT_TYPE_COUNT) {
            fclose(f);
            catalogue_clear();
            return -1;
        }
        if (catalogue_add(&e) < 0) {
            /* Duplicate id or full: skip rather than abort the whole load. */
            continue;
        }
    }

    fclose(f);
    return 0;
}