/*
 * PSP Store - online catalogue synchronisation (two-phase, atomic commit).
 *
 * The refresh is split into two phases so that a failed or interrupted download
 * can never commit an incomplete catalogue:
 *
 *   1. download: the remote PKGi CSV is streamed to a *temporary* file on the
 *      Memory Stick (bounded 1 KiB chunks; never fully buffered in RAM). If the
 *      transfer fails for any reason the temporary file is deleted and the
 *      existing catalogue is left untouched.
 *
 *   2. import: only after a complete download does the caller import records
 *      from the temporary file through the existing catalogue_import_entry()
 *      (validate + stable-id dedupe + PSPCAT2 persistence). Import is pumped in
 *      bounded batches so the caller (the UI thread) stays responsive and no
 *      second permanent database is introduced. The temporary file is removed
 *      once import finishes.
 *
 * Source: the maintained pspdev homebrew database,
 *   https://pspdev.github.io/homebrew/pkgi.txt  (PKGi CSV, one record/line:
 *   contentid,type,name,description,rap,url,size,checksum).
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

/* Byte-progress callback (worker thread). total is 0 when unknown. */
typedef void (*SyncProgressFn)(unsigned int downloaded, unsigned int total,
                               void *ctx);

/* Phase 1: stream the remote catalogue to temp_path.
   On success returns 0 and writes the number of newline-terminated records to
   *retrieved_lines and the HTTP status to *http_status. On any failure the
   temporary file is removed and a negative NET_ERR_* value is returned; the
   existing catalogue is not touched. prog/prog_ctx (may be NULL) receive byte
   progress as the body arrives. */
int catalogue_sync_download(const char *url, const char *temp_path,
                            volatile int *cancel, int *retrieved_lines,
                            int *http_status,
                            SyncProgressFn prog, void *prog_ctx);

/* Phase 2: import up to max_lines records from temp_path into the catalogue,
   appending to *st. Sets *done to 1 once the whole file has been consumed.
   The file position is kept between calls; call catalogue_sync_close() when
   finished or on error. Returns 0 on success, negative NET_ERR_* on error.
   Only the calling (UI) thread may call this. */
int catalogue_sync_import(const char *temp_path, int max_lines,
                          SyncStats *st, int *done, volatile int *cancel);

/* Close the open import file (if any). */
void catalogue_sync_close(void);

/* Delete the temporary file (safe if it does not exist). */
void catalogue_sync_remove(const char *temp_path);

#endif /* PSPSTORE_CATALOGUE_SYNC_H */