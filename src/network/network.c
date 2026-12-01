/*
 * PSP Store - networking subsystem implementation.
 *
 * Threading model
 * ---------------
 * A single reusable worker thread performs the slow operations (Wi-Fi
 * association and the catalogue *download*). The worker never touches the
 * catalogue or g_net. It publishes its progress/results into a private message
 * protected by a seqlock (g_msg), which the UI thread consumes each frame.
 *
 * The UI thread owns g_net and the catalogue: it applies worker messages,
 * pumps the staged import in bounded batches, and is therefore the only thread
 * that ever reads or mutates catalogue state. The UI can never observe a
 * half-updated catalogue or a torn status message.
 *
 * Diagnostics: key lifecycle events are appended to "net.log" next to the
 * EBOOT so that thread-creation, WLAN-switch, saved-profile and APCTL failures
 * can be diagnosed on real hardware (where there is no console).
 *
 * Verified PSPSDK entry points:
 *   sceUtilityLoadModule / sceUtilityUnloadModule   (psputility_modules.h)
 *   sceNetInit / sceNetTerm                          (pspnet.h)
 *   sceNetInetInit / sceNetInetTerm                  (pspnet_inet.h)
 *   sceNetApctlInit / sceNetApctlTerm
 *     / sceNetApctlConnect / sceNetApctlDisconnect
 *     / sceNetApctlGetState                          (pspnet_apctl.h)
 *   sceNetResolverInit / sceNetResolverTerm          (pspnet_resolver.h)
 *   sceHttpInit / sceHttpEnd                         (psphttp.h)
 *   sceSslInit / sceSslEnd                           (pspssl.h)
 *   sceHttpsInit / sceHttpsEnd
 *     / sceHttpsLoadDefaultCert                      (psphttp.h)
 *   sceWlanGetSwitchState                            (pspwlan.h)
 *   sceRtcGetCurrentClock / sceRtcGetTime_t          (psprtc.h)
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pspkernel.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <psphttp.h>
#include <pspssl.h>
#include <pspwlan.h>
#include <psprtc.h>
#include <psputility.h>
#include <psputility_modules.h>

#include "core/state.h"
#include "catalogue/catalogue.h"
#include "network/network.h"
#include "network/http.h"
#include "network/catalogue_sync.h"

#define NET_CONFIG_FILE   "net.cfg"
#define NET_LOG_FILE      "net.log"
#define NET_REFRESH_TMP   "catalogue.refresh"
#define DEFAULT_SOURCE    "https://pspdev.github.io/homebrew/pkgi.txt"

#define CONNECT_POLLS     600   /* 600 * 50ms = 30s association timeout */
#define CONNECT_POLL_US   (50 * 1000)
#define WORKER_STACK      0x8000
#define WORKER_PRIO       0x11
#define IMPORT_BATCH      16    /* records imported per frame (UI thread) */
#define SHUTDOWN_TRIES    700   /* up to ~35s for a graceful worker exit */

/* Which subsystems were successfully initialised (for clean shutdown). */
static unsigned int g_initmask;
#define INIT_NET      0x01u
#define INIT_INET     0x02u
#define INIT_APCTL    0x04u
#define INIT_RESOLVER 0x08u
#define INIT_HTTP     0x10u
#define INIT_SSL      0x20u
#define INIT_HTTPS    0x40u

static int  g_inited;
static int  g_worker_thid = -1;
static volatile int g_worker_run;
static volatile int g_worker_busy;
static volatile int g_worker_done;
static volatile int g_job;       /* 0 none, 1 connect, 2 refresh */
static volatile int g_cancel;

/* Worker -> UI message, protected by a seqlock (even seq = stable). */
typedef struct {
    volatile uint32_t seq;
    NetState state;
    NetError error;
    char   status[96];
    int    stage_ready;          /* a complete download is waiting */
    char   stage_path[300];
    int    stage_lines;
    int    stage_status;
    int    stage_id;
} WorkerMsg;
static WorkerMsg g_msg;

/* UI-thread-only staging/import state. */
static int  g_stage_ready;
static char g_stage_path[300];
static int  g_stage_lines;
static int  g_stage_status;
static int  g_importing;
static int  g_stage_counter;
static int  g_last_stage_id;
static uint32_t g_last_applied_seq;
static SyncStats g_cur_stats;

NetStatus g_net;

/* ---- diagnostics (append to net.log; never blocks the UI) ---- */
static void diag(const char *fmt, ...)
{
    char path[300];
    char line[160];
    va_list ap;
    FILE *f;

    snprintf(path, sizeof path, "%s%s", g_base_dir, NET_LOG_FILE);
    f = fopen(path, "a");
    if (!f)
        return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(f, "%s\n", line);
    fclose(f);
}

/* ---- seqlock message helpers ---- */
static void msg_begin(void) { g_msg.seq++; }   /* odd = writer active */
static void msg_end(void)   { g_msg.seq++; }   /* even = stable */

/* Copy a stable message into out. Returns 1 on success, 0 if the writer was
   active or wrote during the read (caller should retry next frame). */
static int msg_take(WorkerMsg *out)
{
    uint32_t s1 = g_msg.seq;
    uint32_t s2;

    if (s1 & 1u)
        return 0;
    *out = g_msg;
    s2 = g_msg.seq;
    return (s1 == s2) ? 1 : 0;
}

/* ---- helpers (UI thread) ---- */
static void set_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_net.status, sizeof g_net.status, fmt, ap);
    va_end(ap);
}

static unsigned int now_seconds(void)
{
    ScePspDateTime dt;
    time_t t = 0;

    if (sceRtcGetCurrentClock(&dt, 0) < 0)
        return 0;
    if (sceRtcGetTime_t(&dt, &t) < 0)
        return 0;
    return (unsigned int)t;
}

void network_format_last_refresh(char *buf, int bufsz)
{
    time_t t;
    struct tm *tm;

    if (bufsz <= 0)
        return;
    if (!g_net.last_refresh_valid || g_net.last_refresh_time == 0) {
        snprintf(buf, bufsz, "Never");
        return;
    }
    t = (time_t)g_net.last_refresh_time;
    tm = gmtime(&t);
    if (tm)
        snprintf(buf, bufsz, "%04d-%02d-%02d %02d:%02d",
                 tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                 tm->tm_hour, tm->tm_min);
    else
        snprintf(buf, bufsz, "Unknown");
}

/* ---- tiny config persistence (source URL + last refresh) ---- */
static void load_net_config(void)
{
    char path[300];
    FILE *f;
    char line[160];

    snprintf(path, sizeof path, "%s%s", g_base_dir, NET_CONFIG_FILE);
    f = fopen(path, "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl)
            *nl = 0;
        if (strncmp(line, "source=", 7) == 0) {
            if (line[7] != 0) {
                size_t n = strlen(line + 7);
                if (n >= sizeof g_net.source)
                    n = sizeof g_net.source - 1;
                memcpy(g_net.source, line + 7, n);
                g_net.source[n] = 0;
            }
        } else if (strncmp(line, "last_refresh=", 13) == 0) {
            unsigned int v = (unsigned int)strtoul(line + 13, (char **)0, 10);
            if (v != 0) {
                g_net.last_refresh_time = v;
                g_net.last_refresh_valid = 1;
            }
        }
    }
    fclose(f);
}

static void save_net_config(void)
{
    char path[300];
    FILE *f;

    snprintf(path, sizeof path, "%s%s", g_base_dir, NET_CONFIG_FILE);
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "# PSP Store network configuration\n");
    fprintf(f, "source=%s\n", g_net.source);
    fprintf(f, "last_refresh=%u\n", g_net.last_refresh_time);
    fclose(f);
}

/* ---- worker thread (publishes to g_msg only) ---- */
static void do_connect(void)
{
    int state = 0;
    int i;
    int sw;
    int r;

    sw = sceWlanGetSwitchState() ? 1 : 0;
    diag("connect: begin switch=%d", sw);
    if (sw == 0) {
        msg_begin();
        g_msg.state = NET_STATE_DISCONNECTED;
        g_msg.error = NET_ERR_SWITCH_OFF;
        snprintf(g_msg.status, sizeof g_msg.status,
                 "Wi-Fi switch is OFF - turn it on");
        msg_end();
        return;
    }

    msg_begin();
    g_msg.state = NET_STATE_CONNECTING;
    g_msg.error = NET_ERR_NONE;
    snprintf(g_msg.status, sizeof g_msg.status, "Connecting to Wi-Fi...");
    msg_end();

    /* Connect using the first saved profile (index 0). */
    r = sceNetApctlConnect(0);
    if (r < 0) {
        diag("connect: apctl connect failed r=%08x", r);
        msg_begin();
        g_msg.state = NET_STATE_DISCONNECTED;
        g_msg.error = NET_ERR_NO_PROFILE;
        snprintf(g_msg.status, sizeof g_msg.status,
                 "No saved Wi-Fi profile on PSP");
        msg_end();
        return;
    }

    for (i = 0; i < CONNECT_POLLS; i++) {
        if (g_cancel) {
            diag("connect: cancelled");
            msg_begin();
            g_msg.state = NET_STATE_DISCONNECTED;
            g_msg.error = NET_ERR_CANCELLED;
            snprintf(g_msg.status, sizeof g_msg.status, "Cancelled");
            msg_end();
            return;
        }
        if (sceNetApctlGetState(&state) < 0) {
            diag("connect: getstate failed");
            break;
        }
        if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            diag("connect: got ip");
            msg_begin();
            g_msg.state = NET_STATE_CONNECTED;
            g_msg.error = NET_ERR_NONE;
            snprintf(g_msg.status, sizeof g_msg.status, "Connected");
            msg_end();
            return;
        }
        sceKernelDelayThread(CONNECT_POLL_US);
    }

    diag("connect: timeout last state=%d", state);
    msg_begin();
    g_msg.state = NET_STATE_DISCONNECTED;
    g_msg.error = NET_ERR_CONNECT_TIMEOUT;
    snprintf(g_msg.status, sizeof g_msg.status,
             "Connection timed out (state %d)", state);
    msg_end();
}

static void do_refresh(void)
{
    char tmp[300];
    int lines = 0;
    int status = 0;
    int r;

    msg_begin();
    g_msg.state = NET_STATE_REFRESHING;
    g_msg.error = NET_ERR_NONE;
    g_msg.stage_ready = 0;
    snprintf(g_msg.status, sizeof g_msg.status, "Refreshing catalogue...");
    msg_end();

    snprintf(tmp, sizeof tmp, "%s%s", g_base_dir, NET_REFRESH_TMP);
    r = catalogue_sync_download(g_net.source, tmp, &g_cancel, &lines, &status);
    diag("refresh: download r=%d http=%d lines=%d", r, status, lines);

    if (r != 0) {
        /* Download failed: the temporary file is already removed and the
           existing catalogue is untouched. */
        msg_begin();
        g_msg.state = NET_STATE_REFRESH_FAILED;
        g_msg.error = (NetError)(-r);
        g_msg.stage_ready = 0;
        snprintf(g_msg.status, sizeof g_msg.status, "Refresh failed (err %d)", -r);
        msg_end();
        return;
    }

    /* Complete download staged; the UI thread will import it. */
    msg_begin();
    g_msg.state = NET_STATE_REFRESHING;
    g_msg.error = NET_ERR_NONE;
    g_msg.stage_ready = 1;
    g_msg.stage_id = ++g_stage_counter;
    snprintf(g_msg.stage_path, sizeof g_msg.stage_path, "%s", tmp);
    g_msg.stage_lines = lines;
    g_msg.stage_status = status;
    snprintf(g_msg.status, sizeof g_msg.status, "Catalogue downloaded, importing...");
    msg_end();
}

static int worker_thread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;

    while (g_worker_run) {
        int job = g_job;
        if (job) {
            g_job = 0;
            g_worker_busy = 1;
            if (job == 1)
                do_connect();
            else if (job == 2)
                do_refresh();
            g_worker_busy = 0;
        } else {
            sceKernelDelayThread(50 * 1000);   /* idle poll, 50ms */
        }
    }
    g_worker_done = 1;
    return 0;
}

/* ---- UI-thread import pump ---- */
static void pump_import(void)
{
    int done = 0;
    int r;

    if (g_stage_ready && !g_importing) {
        g_importing = 1;
        memset(&g_cur_stats, 0, sizeof g_cur_stats);
        g_cur_stats.http_status = g_stage_status;
        g_net.state = NET_STATE_REFRESHING;
        set_status("Importing catalogue...");
    }
    if (!g_importing)
        return;

    r = catalogue_sync_import(g_stage_path, IMPORT_BATCH, &g_cur_stats,
                              &done, &g_cancel);
    if (r != 0) {
        catalogue_sync_close();
        catalogue_sync_remove(g_stage_path);
        g_importing = 0;
        g_stage_ready = 0;
        g_net.state = NET_STATE_REFRESH_FAILED;
        g_net.error = (NetError)(-r);
        set_status("Import failed (err %d)", -r);
        return;
    }

    /* Publish live counters. */
    g_net.entries_retrieved = g_cur_stats.retrieved;
    g_net.entries_added     = g_cur_stats.added;
    g_net.entries_updated   = g_cur_stats.updated;
    g_net.entries_rejected  = g_cur_stats.rejected;

    if (done) {
        catalogue_sync_remove(g_stage_path);
        g_importing = 0;
        g_stage_ready = 0;
        g_net.state = NET_STATE_REFRESH_COMPLETE;
        g_net.error = NET_ERR_NONE;
        g_net.last_refresh_time = now_seconds();
        g_net.last_refresh_valid = 1;
        g_net.catalogue_count = catalogue_count();
        save_net_config();
        set_status("Refresh complete: +%d, %d dup, %d bad",
                   g_cur_stats.added, g_cur_stats.updated,
                   g_cur_stats.rejected);
    }
}

/* ---- public API ---- */
void network_init(void)
{
    static const int mods[] = {
        PSP_MODULE_NET_COMMON, PSP_MODULE_NET_INET, PSP_MODULE_NET_PARSEURI,
        PSP_MODULE_NET_PARSEHTTP, PSP_MODULE_NET_HTTP, PSP_MODULE_NET_SSL
    };
    int i;
    int ok = 1;
    int loadfail = 0;

    memset(&g_net, 0, sizeof g_net);
    memset(&g_msg, 0, sizeof g_msg);
    g_initmask = 0;
    g_inited = 0;
    g_worker_thid = -1;
    g_job = 0;
    g_cancel = 0;
    g_worker_busy = 0;
    g_worker_done = 0;
    g_stage_ready = 0;
    g_importing = 0;
    g_stage_counter = 0;
    g_last_stage_id = 0;
    g_last_applied_seq = 0;

    g_net.state = NET_STATE_DISCONNECTED;
    g_net.error = NET_ERR_NONE;
    g_net.wlan_switch_on = sceWlanGetSwitchState() ? 1 : 0;
    snprintf(g_net.source, sizeof g_net.source, "%s", DEFAULT_SOURCE);

    load_net_config();
    g_net.catalogue_count = catalogue_count();

    diag("init: begin switch=%d source=%s", g_net.wlan_switch_on, g_net.source);

    for (i = 0; i < (int)(sizeof mods / sizeof mods[0]); i++) {
        int r = sceUtilityLoadModule(mods[i]);
        if (r < 0 && r != SCE_ERROR_MODULE_ALREADY_LOADED) {
            diag("init: load module %d failed r=%08x", mods[i], r);
            ok = 0;
            loadfail = 1;
            break;
        }
    }
    if (!ok) {
        g_net.error = NET_ERR_INIT;
        set_status("Network modules unavailable");
        g_inited = 1;   /* still allow a clean (partial) shutdown */
        return;
    }

    if (sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000) < 0) { ok = 0; diag("init: net failed"); }
    else g_initmask |= INIT_NET;

    if (ok && sceNetInetInit() < 0) { ok = 0; diag("init: inet failed"); }
    else if (ok) g_initmask |= INIT_INET;

    if (ok && sceNetApctlInit(0x1000, 0x20) < 0) { ok = 0; diag("init: apctl failed"); }
    else if (ok) g_initmask |= INIT_APCTL;

    if (ok && sceNetResolverInit() < 0) { ok = 0; diag("init: resolver failed"); }
    else if (ok) g_initmask |= INIT_RESOLVER;

    if (ok && sceHttpInit(0x20000) < 0) { ok = 0; diag("init: http failed"); }
    else if (ok) g_initmask |= INIT_HTTP;

    if (ok && sceSslInit(0x28000) < 0) { ok = 0; diag("init: ssl failed"); }
    else if (ok) g_initmask |= INIT_SSL;

    if (ok && sceHttpsInit(0, 0, 0, 0) < 0) { ok = 0; diag("init: https failed"); }
    else if (ok) g_initmask |= INIT_HTTPS;

    if (ok)
        sceHttpsLoadDefaultCert(0, 0);   /* verification stays at default */

    g_inited = 1;

    /* The worker is required for any network action. It needs net + apctl
       (connect); HTTP/SSL are only needed for refresh, so a partial init that
       still has net+apctl gets a worker and can at least attempt a connection
       and report a precise error. */
    if (!(g_initmask & INIT_NET) || !(g_initmask & INIT_APCTL)) {
        g_net.error = NET_ERR_INIT;
        set_status("Network init failed");
        diag("init: fatal (net/apctl missing) mask=%02x", g_initmask);
        return;
    }

    g_worker_run = 1;
    g_worker_thid = sceKernelCreateThread("net_worker", worker_thread,
                                          WORKER_PRIO, WORKER_STACK, 0, NULL);
    if (g_worker_thid >= 0) {
        sceKernelStartThread(g_worker_thid, 0, NULL);
        diag("init: worker started thid=%d", g_worker_thid);
    } else {
        g_worker_thid = -1;
        g_net.error = NET_ERR_INIT;
        set_status("Network worker thread failed");
        diag("init: worker create failed thid=%d", g_worker_thid);
        return;
    }

    if (!(g_initmask & INIT_HTTP)) {
        g_net.error = NET_ERR_INIT;
        set_status("Network limited: HTTP unavailable");
        diag("init: http missing (refresh disabled)");
        return;
    }

    if (!g_net.wlan_switch_on) {
        g_net.error = NET_ERR_SWITCH_OFF;
        set_status("Wi-Fi switch is off");
    } else {
        set_status("Disconnected");
    }
    (void)loadfail;
}

void network_shutdown(void)
{
    int tries;

    if (!g_inited)
        return;

    diag("shutdown: begin");
    g_cancel = 1;
    g_worker_run = 0;

    catalogue_sync_close();
    if (g_stage_path[0]) {
        catalogue_sync_remove(g_stage_path);
        g_stage_path[0] = 0;
    }
    g_importing = 0;
    g_stage_ready = 0;

    /* Wait for the worker to finish gracefully; it observes g_cancel inside
       the connect loop and the HTTP read loop. */
    if (g_worker_thid >= 0) {
        tries = SHUTDOWN_TRIES;
        while (tries-- > 0 && !g_worker_done)
            sceKernelDelayThread(50 * 1000);
        if (!g_worker_done) {
            diag("shutdown: worker did not exit, forcing");
            sceKernelTerminateThread(g_worker_thid);   /* last resort only */
        }
        sceKernelDeleteThread(g_worker_thid);
        g_worker_thid = -1;
    }
    catalogue_sync_close();
    diag("shutdown: worker stopped");

    if (g_initmask & INIT_HTTPS)    sceHttpsEnd();
    if (g_initmask & INIT_SSL)      sceSslEnd();
    if (g_initmask & INIT_HTTP)     sceHttpEnd();
    if (g_initmask & INIT_RESOLVER) sceNetResolverTerm();
    if (g_initmask & INIT_APCTL)    sceNetApctlTerm();
    if (g_initmask & INIT_INET)     sceNetInetTerm();
    if (g_initmask & INIT_NET)      sceNetTerm();
    g_initmask = 0;

    sceUtilityUnloadModule(PSP_MODULE_NET_SSL);
    sceUtilityUnloadModule(PSP_MODULE_NET_HTTP);
    sceUtilityUnloadModule(PSP_MODULE_NET_PARSEHTTP);
    sceUtilityUnloadModule(PSP_MODULE_NET_PARSEURI);
    sceUtilityUnloadModule(PSP_MODULE_NET_INET);
    sceUtilityUnloadModule(PSP_MODULE_NET_COMMON);

    g_inited = 0;
    diag("shutdown: done");
}

void network_poll(void)
{
    WorkerMsg m;
    int sw;

    if (!g_inited)
        return;

    /* Physical WLAN switch may change at any time. */
    sw = sceWlanGetSwitchState() ? 1 : 0;
    if (sw != g_net.wlan_switch_on) {
        g_net.wlan_switch_on = sw;
        if (!sw) {
            g_net.ip_address_valid = 0;
            if (g_net.state == NET_STATE_CONNECTED ||
                g_net.state == NET_STATE_CONNECTING) {
                g_net.state = NET_STATE_DISCONNECTED;
                g_net.error = NET_ERR_SWITCH_OFF;
                set_status("Wi-Fi switch is off");
            }
        }
    }

    /* Consume a stable worker message (seqlock). */
    if (msg_take(&m) && m.seq != g_last_applied_seq) {
        g_last_applied_seq = m.seq;
        g_net.state = m.state;
        g_net.error = m.error;
        snprintf(g_net.status, sizeof g_net.status, "%s", m.status);
        if (m.stage_ready && m.stage_id != g_last_stage_id) {
            g_last_stage_id = m.stage_id;
            g_stage_ready = 1;
            g_stage_lines = m.stage_lines;
            g_stage_status = m.stage_status;
            snprintf(g_stage_path, sizeof g_stage_path, "%s", m.stage_path);
        }
    }

    /* Drive the staged import in bounded batches on this (UI) thread. */
    pump_import();
}

void network_connect(void)
{
    diag("ui: connect pressed inited=%d thid=%d job=%d busy=%d imp=%d stage=%d",
         g_inited, g_worker_thid, g_job, g_worker_busy, g_importing,
         g_stage_ready);

    if (!g_inited || g_worker_thid < 0) {
        g_net.error = NET_ERR_INIT;
        set_status("Network unavailable (init failed)");
        state_set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy || g_importing || g_stage_ready) {
        set_status("Busy - a network operation is running");
        state_set_status("Busy");
        return;
    }

    /* Immediate, visible feedback before the worker even runs. */
    g_cancel = 0;
    g_net.state = NET_STATE_CONNECTING;
    g_net.error = NET_ERR_NONE;
    set_status("Starting connection...");
    state_set_status("Starting connection...");
    g_job = 1;
}

void network_disconnect(void)
{
    if (!g_inited || g_worker_thid < 0) {
        set_status("Network unavailable");
        state_set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy || g_importing || g_stage_ready) {
        set_status("Busy");
        state_set_status("Busy");
        return;
    }
    if (g_net.state == NET_STATE_CONNECTED) {
        sceNetApctlDisconnect();
        g_net.state = NET_STATE_DISCONNECTED;
        g_net.ip_address_valid = 0;
        g_net.error = NET_ERR_NONE;
        set_status("Disconnected");
        state_set_status("Disconnected");
        diag("ui: disconnected");
    } else {
        set_status("Not connected");
        state_set_status("Not connected");
    }
}

void network_refresh(void)
{
    diag("ui: refresh pressed inited=%d thid=%d job=%d busy=%d imp=%d stage=%d",
         g_inited, g_worker_thid, g_job, g_worker_busy, g_importing,
         g_stage_ready);

    if (!g_inited || g_worker_thid < 0) {
        g_net.error = NET_ERR_INIT;
        set_status("Network unavailable (init failed)");
        state_set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy || g_importing || g_stage_ready) {
        set_status("Busy - a network operation is running");
        state_set_status("Busy");
        return;
    }

    /* Immediate, visible feedback before the worker even runs. */
    g_cancel = 0;
    g_net.state = NET_STATE_REFRESHING;
    g_net.error = NET_ERR_NONE;
    set_status("Starting refresh...");
    state_set_status("Starting refresh...");
    g_job = 2;
}

void network_get_status(NetStatus *out)
{
    if (out)
        *out = g_net;
}

const char *network_state_name(NetState s)
{
    switch (s) {
    case NET_STATE_DISCONNECTED:    return "Disconnected";
    case NET_STATE_CONNECTING:      return "Connecting";
    case NET_STATE_CONNECTED:       return "Connected";
    case NET_STATE_REFRESHING:      return "Refreshing";
    case NET_STATE_REFRESH_COMPLETE:return "Complete";
    case NET_STATE_REFRESH_FAILED:  return "Failed";
    default:                        return "Unknown";
    }
}