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
 * Module loading uses the SDK's net-specific loader (sceUtilityLoadNetModule,
 * the API the official infrastructure-WiFi sample uses) with a fallback to the
 * generic sceUtilityLoadModule. Only NET_COMMON and NET_INET are required to
 * load; the rest are optional. Only sceNetInit/sceNetInetInit/sceNetApctlInit
 * are required to come up; resolver/HTTP/SSL/HTTPS failures are non-fatal so a
 * Connect attempt can still run and report a precise APCTL result.
 *
 * Diagnostics: every failure appends the exact API name and PSP return code to
 * "net.log" next to the EBOOT, and the on-screen status shows the failing
 * API/code (there is no console on hardware).
 *
 * Verified PSPSDK entry points:
 *   sceUtilityLoadNetModule / sceUtilityUnloadNetModule (psputility_netmodules.h)
 *   sceUtilityLoadModule / sceUtilityUnloadModule       (psputility_modules.h)
 *   sceNetInit / sceNetTerm                             (pspnet.h)
 *   sceNetInetInit / sceNetInetTerm                     (pspnet_inet.h)
 *   sceNetApctlInit / sceNetApctlTerm
 *     / sceNetApctlConnect / sceNetApctlDisconnect
 *     / sceNetApctlGetState                             (pspnet_apctl.h)
 *   sceNetResolverInit / sceNetResolverTerm             (pspnet_resolver.h)
 *   sceHttpInit / sceHttpEnd                            (psphttp.h)
 *   sceSslInit / sceSslEnd                              (pspssl.h)
 *   sceHttpsInit / sceHttpsEnd
 *     / sceHttpsLoadDefaultCert                         (psphttp.h)
 *   sceWlanGetSwitchState                               (pspwlan.h)
 *   sceRtcGetCurrentClock / sceRtcGetTime_t             (psprtc.h)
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
#include <psputility_netmodules.h>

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

/* Which net modules were loaded (bit per module index) for unload. */
static unsigned int g_modmask;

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
    char line[192];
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

/* ---- module loading (net-specific loader, generic fallback) ---- */
struct NetMod { int net; int psp; const char *name; int required; };
static const struct NetMod g_mods[] = {
    { PSP_NET_MODULE_COMMON,    PSP_MODULE_NET_COMMON,    "NET_COMMON",    1 },
    { PSP_NET_MODULE_INET,      PSP_MODULE_NET_INET,      "NET_INET",      1 },
    { PSP_NET_MODULE_PARSEURI,  PSP_MODULE_NET_PARSEURI,  "NET_PARSEURI",  0 },
    { PSP_NET_MODULE_PARSEHTTP, PSP_MODULE_NET_PARSEHTTP, "NET_PARSEHTTP", 0 },
    { PSP_NET_MODULE_HTTP,      PSP_MODULE_NET_HTTP,      "NET_HTTP",      0 },
    { PSP_NET_MODULE_SSL,       PSP_MODULE_NET_SSL,       "NET_SSL",       0 },
};
#define NUM_MODS ((int)(sizeof g_mods / sizeof g_mods[0]))

static int load_modules(int *fail_index, int *fail_rc)
{
    int i;

    g_modmask = 0;
    for (i = 0; i < NUM_MODS; i++) {
        int r = sceUtilityLoadNetModule(g_mods[i].net);
        if (r != 0 && r != SCE_ERROR_MODULE_ALREADY_LOADED) {
            int r2 = sceUtilityLoadModule(g_mods[i].psp);
            if (r2 == 0 || r2 == SCE_ERROR_MODULE_ALREADY_LOADED) {
                r = 0;
            } else {
                r = r2;
            }
        }
        if (r == 0 || r == SCE_ERROR_MODULE_ALREADY_LOADED) {
            g_modmask |= (1u << i);
            diag("init: module %s ok", g_mods[i].name);
        } else {
            diag("init: module %s FAILED r=%08x", g_mods[i].name, r);
            if (g_mods[i].required) {
                *fail_index = i;
                *fail_rc = r;
                return -1;
            }
            /* optional module: continue without it */
        }
    }
    return 0;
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
        diag("connect: sceNetApctlConnect(0) FAILED r=%08x", r);
        msg_begin();
        g_msg.state = NET_STATE_DISCONNECTED;
        g_msg.error = NET_ERR_NO_PROFILE;
        snprintf(g_msg.status, sizeof g_msg.status,
                 "sceNetApctlConnect r=%08x", r);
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
        r = sceNetApctlGetState(&state);
        if (r < 0) {
            diag("connect: sceNetApctlGetState FAILED r=%08x", r);
            break;
        }
        if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            diag("connect: GOT_IP");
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
             "Association timeout (state %d)", state);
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
        msg_begin();
        g_msg.state = NET_STATE_REFRESH_FAILED;
        g_msg.error = (NetError)(-r);
        g_msg.stage_ready = 0;
        snprintf(g_msg.status, sizeof g_msg.status, "Refresh failed (err %d)", -r);
        msg_end();
        return;
    }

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
    int i;
    int ok = 1;
    int fail_index = -1;
    int fail_rc = 0;
    int r;

    memset(&g_net, 0, sizeof g_net);
    memset(&g_msg, 0, sizeof g_msg);
    g_initmask = 0;
    g_modmask = 0;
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

    if (load_modules(&fail_index, &fail_rc) != 0) {
        g_net.error = NET_ERR_INIT;
        set_status("init failed: %s %08x", g_mods[fail_index].name, fail_rc);
        g_inited = 1;   /* allow clean partial shutdown */
        return;
    }

    /* Required stack. */
    r = sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000);
    if (r < 0) { ok = 0; diag("init: sceNetInit FAILED r=%08x", r); }
    else g_initmask |= INIT_NET;

    if (ok) {
        r = sceNetInetInit();
        if (r < 0) { ok = 0; diag("init: sceNetInetInit FAILED r=%08x", r); }
        else g_initmask |= INIT_INET;
    }

    if (ok) {
        r = sceNetApctlInit(0x1000, 0x20);
        if (r < 0) { ok = 0; diag("init: sceNetApctlInit FAILED r=%08x", r); }
        else g_initmask |= INIT_APCTL;
    }

    /* Optional stack: failures are logged but do not prevent Connect. */
    if (ok) {
        r = sceNetResolverInit();
        if (r < 0) diag("init: sceNetResolverInit failed r=%08x (optional)", r);
        else g_initmask |= INIT_RESOLVER;
    }
    if (ok) {
        r = sceHttpInit(0x20000);
        if (r < 0) diag("init: sceHttpInit failed r=%08x (optional)", r);
        else g_initmask |= INIT_HTTP;
    }
    if (ok) {
        r = sceSslInit(0x28000);
        if (r < 0) diag("init: sceSslInit failed r=%08x (optional)", r);
        else g_initmask |= INIT_SSL;
    }
    if (ok) {
        r = sceHttpsInit(0, 0, 0, 0);
        if (r < 0) diag("init: sceHttpsInit failed r=%08x (optional)", r);
        else g_initmask |= INIT_HTTPS;
    }
    if (ok)
        sceHttpsLoadDefaultCert(0, 0);   /* verification stays at default */

    g_inited = 1;

    if (!ok) {
        /* Required stack failed: report which one via the initmask. */
        const char *which = "net";
        if (!(g_initmask & INIT_NET)) which = "sceNetInit";
        else if (!(g_initmask & INIT_INET)) which = "sceNetInetInit";
        else if (!(g_initmask & INIT_APCTL)) which = "sceNetApctlInit";
        g_net.error = NET_ERR_INIT;
        set_status("init failed: %s", which);
        diag("init: fatal, missing %s mask=%02x", which, g_initmask);
        return;
    }

    /* Worker is required for any action; net+apctl are up here. */
    g_worker_run = 1;
    g_worker_thid = sceKernelCreateThread("net_worker", worker_thread,
                                          WORKER_PRIO, WORKER_STACK, 0, NULL);
    if (g_worker_thid >= 0) {
        sceKernelStartThread(g_worker_thid, 0, NULL);
        diag("init: worker started thid=%d", g_worker_thid);
    } else {
        g_worker_thid = -1;
        g_net.error = NET_ERR_INIT;
        set_status("worker thread failed thid=%d", g_worker_thid);
        diag("init: sceKernelCreateThread FAILED thid=%d", g_worker_thid);
        return;
    }

    if (!(g_initmask & INIT_HTTP)) {
        /* Connect still works (net+apctl+worker are up); only refresh is
           unavailable. Do not report a fatal init error here. */
        set_status("HTTP unavailable (refresh disabled)");
        diag("init: HTTP missing, refresh disabled");
    } else if (!g_net.wlan_switch_on) {
        g_net.error = NET_ERR_SWITCH_OFF;
        set_status("Wi-Fi switch is off");
    } else {
        set_status("Disconnected");
    }
    (void)i;
}

void network_shutdown(void)
{
    int tries;
    int i;
    int r;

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

    /* Unload in reverse; use the net loader with generic fallback. */
    for (i = NUM_MODS - 1; i >= 0; i--) {
        if (!(g_modmask & (1u << i)))
            continue;
        r = sceUtilityUnloadNetModule(g_mods[i].net);
        if (r != 0 && r != SCE_ERROR_NET_MODULE_NOT_LOADED)
            sceUtilityUnloadModule(g_mods[i].psp);
    }
    g_modmask = 0;

    g_inited = 0;
    diag("shutdown: done");
}

void network_poll(void)
{
    WorkerMsg m;
    int sw;

    if (!g_inited)
        return;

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

    pump_import();
}

void network_connect(void)
{
    diag("ui: connect pressed inited=%d thid=%d job=%d busy=%d imp=%d stage=%d",
         g_inited, g_worker_thid, g_job, g_worker_busy, g_importing,
         g_stage_ready);

    if (!g_inited || g_worker_thid < 0) {
        /* Keep the specific init-failure status set during network_init. */
        g_net.error = NET_ERR_INIT;
        state_set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy || g_importing || g_stage_ready) {
        set_status("Busy - a network operation is running");
        state_set_status("Busy");
        return;
    }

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
        state_set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy || g_importing || g_stage_ready) {
        set_status("Busy - a network operation is running");
        state_set_status("Busy");
        return;
    }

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