/*
 * PSP Store - networking subsystem (public interface).
 *
 * A small, UI-independent networking core for the PSP:
 *   - loads the PSP network modules and initialises the net/HTTP/SSL stacks;
 *   - detects the physical WLAN switch;
 *   - connects through the first Wi-Fi profile already saved on the device
 *     (the user never types a password into PSP Store);
 *   - runs connection and catalogue-refresh work on a single reusable worker
 *     thread so the renderer is never blocked;
 *   - exposes a snapshot of the current state for the UI to draw.
 *
 * All PSPSDK entry points used here were verified against the installed SDK
 * headers (sceNet*, sceNetApctl*, sceNetResolver*, sceHttp*, sceSsl*,
 * sceHttps*, sceWlan*, sceUtilityLoadModule, sceRtc*). Certificate
 * verification is left at the SDK default (sceHttpsLoadDefaultCert); it is
 * never disabled.
 */
#ifndef PSPSTORE_NETWORK_H
#define PSPSTORE_NETWORK_H

/* Default catalogue source (used when companion mode is disabled). */
#define DEFAULT_SOURCE    "https://pspdev.github.io/homebrew/pkgi.txt"

/* High-level activity state, reported to the UI. */
typedef enum {
    NET_STATE_DISCONNECTED = 0,  /* no Wi-Fi / not associated */
    NET_STATE_CONNECTING,        /* associating / acquiring an IP */
    NET_STATE_CONNECTED,         /* associated and got an IP */
    NET_STATE_REFRESHING,        /* catalogue refresh in progress */
    NET_STATE_REFRESH_COMPLETE,  /* last refresh finished successfully */
    NET_STATE_REFRESH_FAILED     /* last refresh failed */
} NetState;

/* Fine-grained refresh/connect stage, reported to the UI for the progress
   panel. Only ever advanced forward within one operation; reset on a new
   refresh/connect. */
typedef enum {
    NET_STAGE_IDLE = 0,      /* nothing running */
    NET_STAGE_INIT,          /* initialising networking / HTTP(S) stack */
    NET_STAGE_CONNECTING,    /* associating with Wi-Fi / acquiring IP */
    NET_STAGE_RESOLVING,     /* resolving the hostname */
    NET_STAGE_HTTPS_INIT,    /* establishing the secure HTTPS connection */
    NET_STAGE_DOWNLOADING,   /* streaming the catalogue body */
    NET_STAGE_VALIDATING,    /* download complete, records counted */
    NET_STAGE_IMPORTING,     /* importing records into the catalogue */
    NET_STAGE_COMPLETED,     /* finished successfully */
    NET_STAGE_FAILED,        /* finished with an error */
    NET_STAGE_CANCELLED      /* cancelled by the user */
} NetStage;

/* Error codes (0 = none). Returned as negative values by the lower layers. */
typedef enum {
    NET_ERR_NONE = 0,
    NET_ERR_SWITCH_OFF,       /* physical WLAN switch is off */
    NET_ERR_NO_PROFILE,       /* no saved Wi-Fi profile / connect refused */
    NET_ERR_CONNECT_TIMEOUT,  /* did not reach GOT_IP in time */
    NET_ERR_INIT,             /* module / library initialisation failed */
    NET_ERR_HTTP,             /* HTTP transport error */
    NET_ERR_BAD_RESPONSE,     /* non-2xx status or malformed response */
    NET_ERR_CANCELLED,        /* operation cancelled */
    NET_ERR_TOO_LARGE,        /* response exceeded the bounded limit */
    NET_ERR_CONNECT_FAILED    /* sceNetApctlConnect returned an error */
} NetError;

/* Snapshot of the networking state, safe for the UI to read. */
typedef struct {
    NetState     state;
    NetError     error;
    int          wlan_switch_on;      /* 1 if the physical switch is on */
    int          ip_address_valid;    /* 1 once GOT_IP has been reached */
    char         source[96];          /* catalogue source URL */
    char         status[96];          /* human-readable status line */
    int          last_refresh_valid;  /* 1 if last_refresh_time is set */
    unsigned int last_refresh_time;   /* unix seconds (UTC) of last success */
    int          entries_retrieved;   /* records parsed on last refresh */
    int          entries_added;       /* new entries on last refresh */
    int          entries_updated;     /* duplicates skipped on last refresh */
    int          entries_rejected;    /* malformed / invalid on last refresh */
    int          catalogue_count;     /* entries currently in the catalogue */

    /* Live progress (UI-owned snapshot; worker publishes download progress via
       the seqlock, the UI fills import progress itself). A percentage is only
       shown when prog_total > 0 (download) or prog_records_total > 0 (import);
       it is never invented. */
    NetStage     prog_stage;
    unsigned int prog_downloaded;    /* body bytes received so far */
    unsigned int prog_total;         /* Content-Length, 0 = unknown */
    int          prog_records_done;  /* records imported so far */
    int          prog_records_total; /* total records to import, 0 = unknown */
    int          prog_percent;       /* last overall 0..100 (frozen on end) */
    int          prog_indeterminate; /* 1 = download length unknown */
} NetStatus;

extern NetStatus g_net;

/* Load modules, initialise the network stack and start the worker thread.
   Safe to call even when no network is present: failure is reported through
   g_net.error and never prevents the application from running. */
void network_init(void);

/* Stop the worker, tear the stack down and unload modules. */
void network_shutdown(void);

/* Cheap, non-blocking; call once per frame from the main loop. */
void network_poll(void);

/* User actions. These return immediately; the worker thread does the work. */
void network_connect(void);     /* connect using saved profile 0 */
void network_disconnect(void);  /* disconnect, if safely possible */
void network_refresh(void);     /* refresh the catalogue (connects if needed) */
void network_cancel(void);      /* request cancellation of the active op */

/* Set the catalogue source URL (used when companion mode is toggled). */
void network_set_source(const char *url);

/* TEMPORARY (diagnostic): run the HTTPS endpoint probe (logs to net.log). */
void network_probe(void);

/* Non-zero while a connect/refresh is active (progress panel + Cancel). */
int  network_is_active(void);

/* Copy the current snapshot into out. */
void network_get_status(NetStatus *out);

/* Human-readable name for a state. */
const char *network_state_name(NetState s);

/* Human-readable name for a refresh/connect stage. */
const char *network_stage_name(NetStage s);

/* Overall weighted progress 0..100 across the whole refresh, or -1 when the
   operation has ended (failed/cancelled) so the UI can freeze the last value.
   Only advances on real phase completion or measured within-phase progress;
   never a timer. */
int network_overall_percent(void);

/* Format the last-refresh timestamp into buf ("Never" when unset). */
void network_format_last_refresh(char *buf, int bufsz);

/* Append a diagnostic line to net.log (next to the EBOOT). Used by the HTTP
   layer to record each stage (DNS/connect, TLS/send, HTTP status) so a
   refresh failure can be attributed to the right layer. */
void net_diag(const char *fmt, ...);

/* Accessors for worker-thread flags used by the download manager. */
int  network_job_get(void);
void network_job_set(int job);
int  network_cancel_get(void);
void network_cancel_set(int val);
int *network_cancel_ptr(void);

/* TEMPORARY (diagnostic): run an explicit DNS lookup for the host in url and
   log the result. Used by the HTTPS probe. */
void network_dns_check(const char *url);

#endif /* PSPSTORE_NETWORK_H */