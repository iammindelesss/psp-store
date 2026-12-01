/*
 * PSP Store - online catalogue synchronisation.
 *
 * Retrieves the real, maintained PSP homebrew catalogue published by the
 * pspdev project (https://pspdev.github.io/homebrew/pkgi.txt, derived from the
 * Unlicense `pspdev/homebrew` database) and imports it into the existing
 * disk-backed PSPCAT2 catalogue.
 *
 * The source is PKGi's CSV text format, one record per line:
 *
 *   contentid,type,name,description,rap,url,size,checksum
 *
 * The response is parsed line by line (bounded buffer, never fully buffered in
 * RAM). Every record is validated and deduplicated through the existing
 * catalogue_import_entry(); malformed records are rejected and counted, and a
 * failed transfer never clears or corrupts the existing catalogue.
 */
#ifndef PSPSTORE_CATALOGUE_SYNC_H
#define PSPSTORE_CATALOGUE_SYNC_H

typedef struct {
    int retrieved;    /* structurally valid records seen */
    int added;        /* new entries imported */
    int updated;      /* duplicates already present (skipped) */
    int rejected;     /* malformed lines + invalid records */
    int http_status;  /* HTTP status code of the last request */
} SyncStats;

/* Retrieve and import the catalogue from url.
   Returns 0 on success, or a negative NET_ERR_* value on failure. On failure
   the existing catalogue is left untouched (no entries are removed). */
int catalogue_sync_refresh(const char *url, SyncStats *out, volatile int *cancel);

#endif /* PSPSTORE_CATALOGUE_SYNC_H */