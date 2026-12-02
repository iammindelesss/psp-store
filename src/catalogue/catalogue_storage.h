/*
 * PSP Store - low-level disk store for catalogue records.
 *
 * The file is the canonical dataset. Layout (all integers little-endian,
 * written field-by-field so nothing depends on struct padding or host
 * endianness):
 *
 *   Header (CAT_HEADER_SIZE = 20 bytes)
 *     magic[8]      = "PSPCAT2\0"
 *     u32 version   = CAT_CACHE_VERSION
 *     u32 count     = number of records
 *     u32 record    = CAT_RECORD_SIZE
 *   Record[i] (CAT_RECORD_SIZE = 664 bytes) at offset HEADER + i*RECORD
 */
#ifndef PSPSTORE_CATALOGUE_STORAGE_H
#define PSPSTORE_CATALOGUE_STORAGE_H

#include "catalogue/catalogue.h"

#define CAT_CACHE_FILE    "catalogue.cst"
#define CAT_CACHE_TMP     "catalogue.cst.tmp"
#define CAT_CACHE_VERSION 2u

/* Open and validate the store at base_dir (which ends with a separator).
   Returns 0 if opened (possibly empty), -1 if corrupt/unsupported. On -1 the
   catalogue is left empty and the on-disk file is not modified. */
int  catstore_open(const char *base_dir);
void catstore_close(void);

int  catstore_count(void);
int  catstore_read(int index, CatEntry *out);          /* 0, -1 */
int  catstore_append(const CatEntry *e);               /* new index, -1 */
int  catstore_remove(int index);                       /* 0, -1 */
int  catstore_write_record(int index, const CatEntry *e); /* 0, -1 */
int  catstore_clear(void);                             /* 0, -1 */
int  catstore_truncate(int count);                     /* 0, -1 */
int  catstore_flush(void);                             /* 0, -1 */

/* Record (de)serialisation, shared with the manifest importer. */
int  cat_record_pack(const CatEntry *e, unsigned char *buf, int bufsz);
int  cat_record_unpack(const unsigned char *buf, int bufsz, CatEntry *out);

#endif /* PSPSTORE_CATALOGUE_STORAGE_H */