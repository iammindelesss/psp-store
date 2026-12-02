/*
 * PSP Store - catalogue data model and management.
 *
 * A disk-backed, paged catalogue of homebrew entries. The canonical dataset
 * lives in a versioned file on the Memory Stick (see catalogue_storage.h); a
 * bounded page of entries is cached in RAM for fast access. This keeps PSP RAM
 * predictable and removes any fixed ceiling on the total number of entries:
 * the catalogue can hold as many records as the Memory Stick has room for.
 *
 * This module is UI-independent.
 */
#ifndef PSPSTORE_CATALOGUE_H
#define PSPSTORE_CATALOGUE_H

/* Fixed-size string capacities (including the terminating NUL). */
#define CAT_ID_LEN        40
#define CAT_TITLE_LEN     48
#define CAT_DESC_LEN      200
#define CAT_DEV_LEN       40
#define CAT_VERSION_LEN   16
#define CAT_CATEGORY_LEN  32
#define CAT_SOURCE_LEN    24
#define CAT_URL_LEN       128
#define CAT_ART_LEN       128

/* On-disk record layout (see catalogue_storage.c). Kept fixed and explicit so
   the format never depends on compiler padding or host endianness. */
#define CAT_RECORD_SIZE   664
#define CAT_HEADER_SIZE   20

/* Number of entries held in the in-RAM page cache. 32 * 664 ~= 21 KB. */
#define CAT_PAGE_SIZE     32

typedef enum {
    CAT_TYPE_GAME = 0,
    CAT_TYPE_APP,
    CAT_TYPE_EMULATOR,
    CAT_TYPE_UTILITY,
    CAT_TYPE_COUNT
} CatEntryType;

typedef struct {
    char         id[CAT_ID_LEN];          /* stable unique identifier */
    char         title[CAT_TITLE_LEN];
    char         desc[CAT_DESC_LEN];
    char         developer[CAT_DEV_LEN];
    char         version[CAT_VERSION_LEN];
    char         category[CAT_CATEGORY_LEN];
    char         source[CAT_SOURCE_LEN];
    char         download_url[CAT_URL_LEN];
    char         artwork[CAT_ART_LEN];
    unsigned int size;                    /* bytes, 0 = unknown */
    CatEntryType type;
    int          installed;               /* metadata only */
    int          favourite;               /* metadata only */
} CatEntry;

/* Result counters from a manifest import. */
typedef struct {
    int imported;
    int duplicates;
    int rejected;
} CatImportStats;

/* Lifecycle */
void      catalogue_init(void);
void      catalogue_shutdown(void);

/* Storage-backed queries */
int       catalogue_count(void);
CatEntry *catalogue_get(int index);            /* pointer into the page cache */
const char *catalogue_title_at(int index);     /* title, or "" if out of range */
int       catalogue_find_index_by_id(const char *id);  /* -1 if not found */
CatEntry *catalogue_find_by_id(const char *id);

/* Mutation (persisted immediately; see catalogue_storage) */
int       catalogue_add(const CatEntry *entry);   /* index, or -1 */
int       catalogue_remove(int index);            /* 0, or -1 */
void      catalogue_clear(void);
int       catalogue_truncate(int count);          /* 0, or -1 */
int       catalogue_is_duplicate_id(const char *id);
int       catalogue_set_installed(int index, int installed);   /* 0, or -1 */
int       catalogue_set_favourite(int index, int favourite);   /* 0, or -1 */

/* Search / filter / sort - fill caller-provided index arrays */
int       catalogue_search(const char *query, int *out, int max);
int       catalogue_filter_category(const char *category, int *out, int max);
int       catalogue_filter_type(CatEntryType type, int *out, int max);
void      catalogue_sort_alpha(int *order, int count);

/* Import (validation + stable-id dedupe). Reusable by the future online
   catalogue downloader: parse a manifest and call catalogue_import_entry. */
int       catalogue_validate_entry(const CatEntry *entry);      /* 0 valid, -1 */
int       catalogue_import_entry(const CatEntry *entry);        /* 0, 1 dup, -1 */
int       catalogue_import_manifest(const char *path, CatImportStats *stats);

/* Persistent cache */
int       catalogue_load(const char *base_dir);   /* 0 ok/empty, -1 corrupt */
int       catalogue_save(const char *base_dir);   /* 0 ok, -1 fail */

/* Helpers */
const char *catalogue_type_name(CatEntryType type);
int       catalogue_page_size(void);

#endif /* PSPSTORE_CATALOGUE_H */