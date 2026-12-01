/*
 * PSP Store - catalogue data model and management.
 *
 * A fixed-capacity, allocation-free catalogue of homebrew entries. Entries
 * are stored in a static array (PSP-friendly, no per-entry malloc) and are
 * manipulated through the functions below. This module is UI-independent.
 */
#ifndef PSPSTORE_CATALOGUE_H
#define PSPSTORE_CATALOGUE_H

#define CAT_MAX_ENTRIES   512

#define CAT_ID_LEN        40
#define CAT_TITLE_LEN     48
#define CAT_DESC_LEN      200
#define CAT_DEV_LEN       40
#define CAT_VERSION_LEN   16
#define CAT_CATEGORY_LEN  32
#define CAT_SOURCE_LEN    24
#define CAT_URL_LEN       128
#define CAT_ART_LEN       128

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

/* Lifecycle */
void      catalogue_init(void);
void      catalogue_shutdown(void);

/* Queries */
int       catalogue_count(void);
CatEntry *catalogue_get(int index);
CatEntry *catalogue_find_by_id(const char *id);

/* Mutation (no persistence here; see catalogue_storage) */
int       catalogue_add(const CatEntry *entry);   /* index, or -1 */
int       catalogue_remove(int index);            /* 0, or -1 */
void      catalogue_clear(void);
int       catalogue_is_duplicate_id(const char *id);

/* Search / filter / sort - fill caller-provided index arrays */
int       catalogue_search(const char *query, int *out, int max);
int       catalogue_filter_category(const char *category, int *out, int max);
int       catalogue_filter_type(CatEntryType type, int *out, int max);
void      catalogue_sort_alpha(int *order, int count);

/* Helpers */
const char *catalogue_type_name(CatEntryType type);

#endif /* PSPSTORE_CATALOGUE_H */