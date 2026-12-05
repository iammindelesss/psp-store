/*
 * PSP Store - download manager.
 *
 * Downloads homebrew files through the PC companion's /api/download endpoint
 * (plain local HTTP), not directly from the internet. The companion performs
 * verified HTTPS to the official source and validates checksums before
 * serving; the PSP records the catalogue checksum for reporting and saves
 * the validated file to the Memory Stick.
 *
 * Downloads run on the networking worker thread so the UI stays responsive.
 * Cancellation closes the HTTP request, deletes any partial file, and leaves
 * no corrupted installation.
 */
#ifndef PSPSTORE_DOWNLOAD_H
#define PSPSTORE_DOWNLOAD_H

#include "catalogue/catalogue.h"

typedef enum {
    DL_STATE_QUEUED = 0,       /* waiting to start */
    DL_STATE_DOWNLOADING,      /* receiving bytes from companion */
    DL_STATE_VALIDATING,       /* download complete, awaiting save */
    DL_STATE_COMPLETED,        /* file saved to Memory Stick */
    DL_STATE_FAILED,           /* download or save failed */
    DL_STATE_CANCELLED,        /* cancelled by the user */
} DlState;

#define MAX_DOWNLOADS 16
#define DL_PATH_MAX 256

typedef struct {
    char id[CAT_ID_LEN];           /* stable catalogue entry id */
    char title[CAT_TITLE_LEN];     /* human-readable title */
    char url[DL_PATH_MAX];         /* companion download URL */
    char path[DL_PATH_MAX];        /* final save path on Memory Stick */
    char tmp_path[DL_PATH_MAX];    /* temp path during download */
    char checksum[128];            /* expected checksum from catalogue */
    char checksum_algo[16];        /* md5 / sha1 / sha256 or empty */
    int  checksum_validated;       /* 1 = companion validated before serving */
    DlState state;
    unsigned int bytes_downloaded;
    unsigned int total_bytes;
    int  http_status;              /* HTTP status from companion */
    char error[128];               /* human-readable error message */
} DlEntry;

/* Initialise the download manager. Call at start-up. */
void dl_init(void);

/* Shut down the download manager. Cancels any active download. */
void dl_shutdown(void);

/* Add a download to the queue. Returns the download index, or -1 if the
   queue is full or the entry is already queued/downloading. */
int dl_add(const char *entry_id, const char *title, const char *url,
           const char *path, const char *checksum, const char *checksum_algo);

/* Get a download entry by index. Returns NULL if out of range. */
DlEntry *dl_get(int index);

/* Number of downloads in the queue. */
int dl_count(void);

/* Cancel a download by index. Returns 0 on success, -1 if not found or
   not cancellable. */
int dl_cancel(int index);

/* Cancel all queued/downloading downloads. */
void dl_cancel_all(void);

/* Non-zero while any download is queued or downloading. */
int dl_is_active(void);

/* Pump the download manager (call from the UI thread each frame). Updates
   UI-visible fields from the worker thread's progress. */
void dl_pump(void);

/* Perform one download (called from the network worker thread when
   g_job == 4). */
void do_download(void);

/* Returns the downloads directory name (relative to base_dir). */
const char *dl_downloads_dir(void);

#endif /* PSPSTORE_DOWNLOAD_H */
