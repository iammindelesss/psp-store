/*
 * PSP Store - catalogue management.
 */
#include <string.h>

#include "catalogue/catalogue.h"

static CatEntry g_entries[CAT_MAX_ENTRIES];
static int g_count;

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

/* ---- lifecycle ---- */
void catalogue_init(void)
{
    memset(g_entries, 0, sizeof g_entries);
    g_count = 0;
}

void catalogue_shutdown(void)
{
    g_count = 0;
}

/* ---- queries ---- */
int catalogue_count(void)
{
    return g_count;
}

CatEntry *catalogue_get(int index)
{
    if (index < 0 || index >= g_count)
        return (CatEntry *)0;
    return &g_entries[index];
}

CatEntry *catalogue_find_by_id(const char *id)
{
    int i;
    if (!id)
        return (CatEntry *)0;
    for (i = 0; i < g_count; i++) {
        if (ci_equal(g_entries[i].id, id))
            return &g_entries[i];
    }
    return (CatEntry *)0;
}

int catalogue_is_duplicate_id(const char *id)
{
    return catalogue_find_by_id(id) != (CatEntry *)0;
}

/* ---- mutation ---- */
int catalogue_add(const CatEntry *entry)
{
    if (!entry || entry->id[0] == 0)
        return -1;
    if (g_count >= CAT_MAX_ENTRIES)
        return -1;
    if (catalogue_is_duplicate_id(entry->id))
        return -1;

    g_entries[g_count] = *entry;
    g_count++;
    return g_count - 1;
}

int catalogue_remove(int index)
{
    if (index < 0 || index >= g_count)
        return -1;
    if (index < g_count - 1) {
        memmove(&g_entries[index], &g_entries[index + 1],
                (size_t)(g_count - index - 1) * sizeof(CatEntry));
    }
    g_count--;
    return 0;
}

void catalogue_clear(void)
{
    g_count = 0;
}

/* ---- search / filter ---- */
int catalogue_search(const char *query, int *out, int max)
{
    int i, n = 0;
    if (!out || max <= 0)
        return 0;
    if (!query || query[0] == 0)
        return 0;   /* no query -> no results */
    for (i = 0; i < g_count && n < max; i++) {
        if (ci_contains(g_entries[i].title, query) ||
            ci_contains(g_entries[i].desc, query)) {
            out[n++] = i;
        }
    }
    return n;
}

int catalogue_filter_category(const char *category, int *out, int max)
{
    int i, n = 0;
    if (!out || max <= 0 || !category || category[0] == 0)
        return 0;
    for (i = 0; i < g_count && n < max; i++) {
        if (ci_equal(g_entries[i].category, category))
            out[n++] = i;
    }
    return n;
}

int catalogue_filter_type(CatEntryType type, int *out, int max)
{
    int i, n = 0;
    if (!out || max <= 0)
        return 0;
    for (i = 0; i < g_count && n < max; i++) {
        if (g_entries[i].type == type)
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
        j = i - 1;
        while (j >= 0) {
            const char *a = g_entries[order[j]].title;
            const char *b = g_entries[key].title;
            /* compare a > b case-insensitively */
            const char *p = a;
            const char *q = b;
            int greater = 0;
            while (*p && *q) {
                char cp = lower_ascii(*p);
                char cq = lower_ascii(*q);
                if (cp != cq) {
                    greater = (cp > cq);
                    break;
                }
                p++;
                q++;
            }
            if (!greater && *p != 0 && *q == 0)
                greater = 1;   /* a longer than b -> a > b */
            if (!greater)
                break;
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
}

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