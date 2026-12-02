/*
 * PSP Store - catalogue management (disk-backed, paged).
 *
 * The full dataset lives in the store file; only a single page of
 * CAT_PAGE_SIZE entries is cached in RAM. catalogue_get() pages records in on
 * demand, so there is no fixed ceiling on the number of entries and memory use
 * stays bounded and predictable. Search / filter / sort iterate the store by
 * index and are therefore compatible with the paged architecture.
 */
#include <stdio.h>
#include <string.h>

#include "catalogue/catalogue.h"
#include "catalogue/catalogue_storage.h"

/* One RAM page of entries. */
static CatEntry g_page[CAT_PAGE_SIZE];
static int      g_page_start = -1;   /* global index of g_page[0]; -1 = invalid */
static int      g_page_count;        /* valid entries in the page */

static void page_invalidate(void)
{
    g_page_start = -1;
    g_page_count = 0;
}

/* ---- small case-insensitive helpers (no locale dependency) ---- */
static char lower_ascii(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        if (lower_ascii(*a) != lower_ascii(*b))
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

/* Case-insensitive substring test. Empty needle never matches. */
static int ci_contains(const char *hay, const char *needle)
{
    if (!needle || needle[0] == 0)
        return 0;
    for (; *hay; hay++) {
        const char *h = hay;
        const char *n = needle;
        while (*h && *n && lower_ascii(*h) == lower_ascii(*n)) {
            h++;
            n++;
        }
        if (*n == 0)
            return 1;
    }
    return 0;
}

/* Case-insensitive compare for sort (returns <0, 0, >0). */
static int ci_compare(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = lower_ascii(*a);
        char cb = lower_ascii(*b);
        if (ca != cb)
            return (ca < cb) ? -1 : 1;
        a++;
        b++;
    }
    if (*a == 0 && *b == 0)
        return 0;
    return (*a == 0) ? -1 : 1;
}

/* ---- lifecycle ---- */
void catalogue_init(void)
{
    page_invalidate();
}

void catalogue_shutdown(void)
{
    catstore_close();
    page_invalidate();
}

int catalogue_load(const char *base_dir)
{
    int r = catstore_open(base_dir);
    page_invalidate();
    return r;
}

int catalogue_save(const char *base_dir)
{
    (void)base_dir;   /* the store writes through; this just flushes */
    return catstore_flush();
}

/* ---- queries ---- */
int catalogue_count(void)
{
    return catstore_count();
}

CatEntry *catalogue_get(int index)
{
    int page, start, n, i;

    if (index < 0 || index >= catstore_count())
        return (CatEntry *)0;

    page  = index / CAT_PAGE_SIZE;
    start = page * CAT_PAGE_SIZE;

    if (g_page_start != start) {
        int total = catstore_count();
        n = total - start;
        if (n > CAT_PAGE_SIZE)
            n = CAT_PAGE_SIZE;
        for (i = 0; i < n; i++) {
            if (catstore_read(start + i, &g_page[i]) != 0)
                memset(&g_page[i], 0, sizeof g_page[i]);   /* zero on error */
        }
        g_page_start = start;
        g_page_count = n;
    }

    if (index - start < 0 || index - start >= g_page_count)
        return (CatEntry *)0;
    return &g_page[index - start];
}

const char *catalogue_title_at(int index)
{
    CatEntry *e = catalogue_get(index);
    return e ? e->title : "";
}

int catalogue_find_index_by_id(const char *id)
{
    int i, total;
    if (!id)
        return -1;
    total = catstore_count();
    for (i = 0; i < total; i++) {
        CatEntry *e = catalogue_get(i);
        if (e && ci_equal(e->id, id))
            return i;
    }
    return -1;
}

CatEntry *catalogue_find_by_id(const char *id)
{
    int idx = catalogue_find_index_by_id(id);
    return (idx >= 0) ? catalogue_get(idx) : (CatEntry *)0;
}

int catalogue_is_duplicate_id(const char *id)
{
    return catalogue_find_index_by_id(id) >= 0;
}

/* ---- mutation ---- */
static int entry_basic_ok(const CatEntry *e)
{
    if (!e || e->id[0] == 0)
        return 0;
    if ((int)e->type < 0 || (int)e->type >= (int)CAT_TYPE_COUNT)
        return 0;
    return 1;
}

int catalogue_add(const CatEntry *entry)
{
    int idx;

    if (!entry_basic_ok(entry))
        return -1;
    if (catalogue_is_duplicate_id(entry->id))
        return -1;

    idx = catstore_append(entry);
    if (idx < 0)
        return -1;
    page_invalidate();
    return idx;
}

int catalogue_remove(int index)
{
    if (catstore_remove(index) != 0)
        return -1;
    page_invalidate();
    return 0;
}

void catalogue_clear(void)
{
    catstore_clear();
    page_invalidate();
}

/* Drop the tail of the catalogue back to count records (transactional rollback
   for a cancelled import). The page cache is invalidated so subsequent reads
   reflect the truncated store. */
int catalogue_truncate(int count)
{
    if (catstore_truncate(count) != 0)
        return -1;
    page_invalidate();
    return 0;
}

int catalogue_set_installed(int index, int installed)
{
    CatEntry *e = catalogue_get(index);
    if (!e)
        return -1;
    e->installed = installed ? 1 : 0;
    if (catstore_write_record(index, e) != 0)
        return -1;
    return 0;
}

int catalogue_set_favourite(int index, int favourite)
{
    CatEntry *e = catalogue_get(index);
    if (!e)
        return -1;
    e->favourite = favourite ? 1 : 0;
    if (catstore_write_record(index, e) != 0)
        return -1;
    return 0;
}

/* ---- search / filter ---- */
int catalogue_search(const char *query, int *out, int max)
{
    int i, n = 0, total;
    if (!out || max <= 0)
        return 0;
    if (!query || query[0] == 0)
        return 0;   /* no query -> no results */
    total = catstore_count();
    for (i = 0; i < total && n < max; i++) {
        CatEntry *e = catalogue_get(i);
        if (!e)
            continue;
        if (ci_contains(e->title, query) || ci_contains(e->desc, query))
            out[n++] = i;
    }
    return n;
}

int catalogue_filter_category(const char *category, int *out, int max)
{
    int i, n = 0, total;
    if (!out || max <= 0 || !category || category[0] == 0)
        return 0;
    total = catstore_count();
    for (i = 0; i < total && n < max; i++) {
        CatEntry *e = catalogue_get(i);
        if (e && ci_equal(e->category, category))
            out[n++] = i;
    }
    return n;
}

int catalogue_filter_type(CatEntryType type, int *out, int max)
{
    int i, n = 0, total;
    if (!out || max <= 0)
        return 0;
    total = catstore_count();
    for (i = 0; i < total && n < max; i++) {
        CatEntry *e = catalogue_get(i);
        if (e && e->type == type)
            out[n++] = i;
    }
    return n;
}

/* ---- sort (insertion sort of an index order by title, case-insensitive) ---- */
void catalogue_sort_alpha(int *order, int count)
{
    int i, j;
    if (!order || count <= 0)
        return;
    for (i = 0; i < count; i++)
        order[i] = i;
    for (i = 1; i < count; i++) {
        int key = order[i];
        char key_title[CAT_TITLE_LEN];
        CatEntry *ek = catalogue_get(key);
        if (!ek)
            continue;
        memcpy(key_title, ek->title, sizeof key_title);
        key_title[CAT_TITLE_LEN - 1] = 0;

        j = i - 1;
        while (j >= 0) {
            char prev_title[CAT_TITLE_LEN];
            CatEntry *ep = catalogue_get(order[j]);
            if (!ep)
                break;
            memcpy(prev_title, ep->title, sizeof prev_title);
            prev_title[CAT_TITLE_LEN - 1] = 0;

            if (ci_compare(prev_title, key_title) <= 0)
                break;
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
}

/* ---- import / validation ---- */
/* A string field is valid if it is NUL-terminated within its capacity. */
static int field_ok(const char *s, int cap)
{
    int i;
    if (!s)
        return 0;
    for (i = 0; i < cap; i++) {
        if (s[i] == 0)
            return 1;
    }
    return 0;   /* not terminated -> malformed */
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

int catalogue_validate_entry(const CatEntry *e)
{
    if (!e)
        return -1;
    if (!field_ok(e->id, CAT_ID_LEN) || e->id[0] == 0)
        return -1;
    if (!field_ok(e->title, CAT_TITLE_LEN) || e->title[0] == 0)
        return -1;
    if (!field_ok(e->desc, CAT_DESC_LEN))
        return -1;
    if (!field_ok(e->developer, CAT_DEV_LEN))
        return -1;
    if (!field_ok(e->version, CAT_VERSION_LEN))
        return -1;
    if (!field_ok(e->category, CAT_CATEGORY_LEN))
        return -1;
    if (!field_ok(e->source, CAT_SOURCE_LEN))
        return -1;
    if (!field_ok(e->download_url, CAT_URL_LEN))
        return -1;
    if (!field_ok(e->artwork, CAT_ART_LEN))
        return -1;
    if ((int)e->type < 0 || (int)e->type >= (int)CAT_TYPE_COUNT)
        return -1;
    /* Legal homebrew only: a download URL, if present, must be http(s). */
    if (e->download_url[0] != 0 &&
        !starts_with(e->download_url, "http://") &&
        !starts_with(e->download_url, "https://"))
        return -1;
    return 0;
}

int catalogue_import_entry(const CatEntry *entry)
{
    if (catalogue_validate_entry(entry) != 0)
        return -1;
    if (catalogue_is_duplicate_id(entry->id))
        return 1;
    return (catalogue_add(entry) >= 0) ? 0 : -1;
}

/* ---- helpers ---- */
const char *catalogue_type_name(CatEntryType type)
{
    switch (type) {
    case CAT_TYPE_GAME:     return "Game";
    case CAT_TYPE_APP:      return "Application";
    case CAT_TYPE_EMULATOR: return "Emulator";
    case CAT_TYPE_UTILITY:  return "Utility";
    default:                return "Unknown";
    }
}

int catalogue_page_size(void)
{
    return CAT_PAGE_SIZE;
}