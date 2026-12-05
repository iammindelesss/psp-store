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
 * generic sceUtilityLoadModule. Only NET_COMMON and NET_INET are loaded at
 * start-up; PARSEURI/PARSEHTTP/HTTP/SSL are loaded lazily at refresh time so
 * peak start-up memory stays low enough for sceNetInit's pool. Only
 * sceNetInit/sceNetInetInit/sceNetApctlInit are required to come up; a failure
 * to load the optional HTTP/SSL stack never prevents a Wi-Fi connection.
 *
 * Diagnostics: every failure appends the exact API name and PSP return code to
 * "net.log" next to the EBOOT, and the on-screen status shows the failing
 * API/code (there is no console on hardware). Memory is measured with
 * sceKernelTotalFreeMemSize()/sceKernelMaxFreeMemSize() before and after each
 * module load and immediately before sceNetInit, so allocation failures can be
 * diagnosed rather than hidden.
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
#include "network/companion.h"
#include "network/download.h"
#include "network/https_probe.h"

#define NET_CONFIG_FILE   "net.cfg"
#define NET_LOG_FILE      "net.log"
#define NET_REFRESH_TMP   "catalogue.refresh"

#define CONNECT_POLLS     600   /* 600 * 50ms = 30s association timeout */
#define CONNECT_POLL_US   (50 * 1000)
#define WORKER_STACK      0x8000
#define WORKER_PRIO       0x11
#define IMPORT_BATCH      16    /* records imported per frame (UI thread) */
#define SHUTDOWN_TRIES    700   /* up to ~35s for a graceful worker exit */
#define NET_POOL_SIZE     0x20000   /* sceNetInit memory pool (128 KiB) */
#define APCTL_PROFILE     1         /* fallback: first netparam config ID (1-based) */
#define MAX_NET_CONFIGS   16        /* upper bound for saved-config enumeration */
#define APCTL_STACK       0x8000    /* APCTL internal thread stack (32 KiB) */
#define APCTL_PRIO        0x20      /* APCTL internal thread priority */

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

/* Lazily-loaded HTTP(S) stack (worker thread owns these; UI reads them only
   during shutdown, after the worker has exited). */
static unsigned int g_http_initmask;
static unsigned int g_http_modmask;
static int          g_http_ready;
static int          g_http_err;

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
    int    ip_valid;             /* 1 once an IP address was obtained */
    NetStage prog_stage;         /* fine-grained stage for the progress panel */
    unsigned int prog_downloaded;/* body bytes received so far */
    unsigned int prog_total;     /* Content-Length, 0 = unknown */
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
static int  g_import_base;       /* catalogue count before the current import */

NetStatus g_net;

/* ---- diagnostics (append to net.log; never blocks the UI) ---- */
void net_diag(const char *fmt, ...)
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

/* Internal alias so the rest of the file keeps using the short name. */
#define diag net_diag

/* Append a memory measurement (total free + largest free block) to net.log.
   SceSize is 32-bit; cast to unsigned for %u. */
static void log_mem(const char *where)
{
    SceSize total = sceKernelTotalFreeMemSize();
    SceSize maxb  = sceKernelMaxFreeMemSize();
    diag("mem: %-18s total=%u maxblock=%u",
         where, (unsigned int)total, (unsigned int)maxb);
}

/* Log the PSP's current date/time (UTC). An invalid clock (e.g. before the
   certificate's notBefore, or after notAfter) makes sceSsl reject an
   otherwise valid chain, so this distinguishes a clock problem from a
   TLS-version/chain problem. */
static void log_clock(void)
{
    ScePspDateTime dt;
    time_t t = 0;
    struct tm *tm;

    if (sceRtcGetCurrentClock(&dt, 0) != 0 || sceRtcGetTime_t(&dt, &t) != 0) {
        diag("clock: sceRtcGetCurrentClock/GetTime_t FAILED");
        return;
    }
    tm = gmtime(&t);
    if (tm)
        diag("clock: %04d-%02d-%02d %02d:%02d:%02d UTC (epoch=%u)",
             tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec, (unsigned int)t);
    else
        diag("clock: gmtime failed (epoch=%u)", (unsigned int)t);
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

/* Publish a stage transition plus an optional status line (worker thread).
   state/error are left unchanged so a refresh stays REFRESHING etc. */
static void publish_stage(NetStage st, const char *fmt, ...)
{
    va_list ap;

    msg_begin();
    g_msg.prog_stage = st;
    if (fmt) {
        va_start(ap, fmt);
        vsnprintf(g_msg.status, sizeof g_msg.status, fmt, ap);
        va_end(ap);
    }
    msg_end();
}

/* Download byte-progress callback (worker thread). Publishes at most every
   32 KiB mid-stream, and always the first (0) and final (downloaded==total)
   updates, so the UI stays live without seqlock churn. */
static unsigned int g_last_prog_bytes;
static void on_download_progress(unsigned int downloaded, unsigned int total,
                                 void *ctx)
{
    (void)ctx;
    if (downloaded != 0 && downloaded != total &&
        downloaded < g_last_prog_bytes + 32768u)
        return;   /* throttled */
    g_last_prog_bytes = downloaded;
    msg_begin();
    g_msg.prog_stage = NET_STAGE_DOWNLOADING;
    g_msg.prog_downloaded = downloaded;
    g_msg.prog_total = total;
    msg_end();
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

/* Module indices (order matters: dependencies load first). */
enum {
    MOD_COMMON = 0, MOD_INET, MOD_PARSEURI, MOD_PARSEHTTP, MOD_HTTP, MOD_SSL
};

/* Load one module with the net-specific loader, falling back to the generic
   loader. Returns 0 on success (or already loaded), the error code otherwise. */
static int load_one_module(int idx)
{
    int r = sceUtilityLoadNetModule(g_mods[idx].net);
    if (r != 0 && r != SCE_ERROR_MODULE_ALREADY_LOADED) {
        int r2 = sceUtilityLoadModule(g_mods[idx].psp);
        r = (r2 == 0 || r2 == SCE_ERROR_MODULE_ALREADY_LOADED) ? 0 : r2;
    }
    return (r == 0 || r == SCE_ERROR_MODULE_ALREADY_LOADED) ? 0 : r;
}

/* Load ONLY the core modules (COMMON, INET) required for association. HTTP/SSL
   are deliberately deferred to refresh time to keep peak start-up memory low
   (loading all six PRX modules exhausted the PSP's free RAM). */
static int load_core_modules(void)
{
    int i;

    g_modmask = 0;
    for (i = MOD_COMMON; i <= MOD_INET; i++) {
        int r;
        log_mem(g_mods[i].name);
        r = load_one_module(i);
        if (r != 0) {
            diag("init: module %s FAILED r=%08x", g_mods[i].name, (unsigned)r);
            return r;
        }
        g_modmask |= (1u << i);
        diag("init: module %s ok", g_mods[i].name);
        log_mem(g_mods[i].name);
    }
    return 0;
}

/* Bring up the HTTP(S) stack on demand (worker thread, refresh only). Loads
   PARSEURI..SSL, then resolver/HTTP/SSL/HTTPS. Any failure returns -1 with the
   exact code in g_http_err; basic Wi-Fi (connect) is unaffected because it
   never calls this. Certificate verification stays at the SDK default. */
static int ensure_http_stack(void)
{
    int i;
    int r;

    if (g_http_ready)
        return 0;

    for (i = MOD_PARSEURI; i <= MOD_SSL; i++) {
        log_mem(g_mods[i].name);
        r = load_one_module(i);
        if (r != 0) {
            diag("http: module %s FAILED r=%08x", g_mods[i].name, (unsigned)r);
            g_http_err = r;
            return -1;
        }
        g_http_modmask |= (1u << i);
        diag("http: module %s ok", g_mods[i].name);
        log_mem(g_mods[i].name);
    }

    r = sceNetResolverInit();
    if (r < 0) { diag("http: sceNetResolverInit FAILED r=%08x", (unsigned)r); g_http_err = r; return -1; }
    g_http_initmask |= INIT_RESOLVER;

    r = sceHttpInit(0x20000);
    if (r < 0) { diag("http: sceHttpInit FAILED r=%08x", (unsigned)r); g_http_err = r; return -1; }
    g_http_initmask |= INIT_HTTP;

    r = sceSslInit(0x28000);
    if (r < 0) { diag("http: sceSslInit FAILED r=%08x", (unsigned)r); g_http_err = r; return -1; }
    g_http_initmask |= INIT_SSL;

    r = sceHttpsInit(0, 0, 0, 0);
    if (r < 0) { diag("http: sceHttpsInit FAILED r=%08x", (unsigned)r); g_http_err = r; return -1; }
    g_http_initmask |= INIT_HTTPS;

    r = sceHttpsLoadDefaultCert(0, 0);   /* verification stays at default */
    if (r < 0) diag("http: sceHttpsLoadDefaultCert FAILED r=%08x", (unsigned)r);
    else diag("http: default cert loaded");

    g_http_ready = 1;
    log_mem("http ready");
    return 0;
}

/* ---- APCTL / DNS helpers (worker thread) ---- */
static const char *apctl_state_name(int s)
{
    switch (s) {
    case PSP_NET_APCTL_STATE_DISCONNECTED: return "DISCONNECTED";
    case PSP_NET_APCTL_STATE_SCANNING:     return "SCANNING";
    case PSP_NET_APCTL_STATE_JOINING:      return "JOINING";
    case PSP_NET_APCTL_STATE_GETTING_IP:   return "GETTING_IP";
    case PSP_NET_APCTL_STATE_GOT_IP:       return "GOT_IP";
    case PSP_NET_APCTL_STATE_EAP_AUTH:     return "EAP_AUTH";
    case PSP_NET_APCTL_STATE_KEY_EXCHANGE: return "KEY_EXCHANGE";
    default:                               return "UNKNOWN";
    }
}

/* Extract the host portion of an http(s) URL into out. */
static void url_host(const char *url, char *out, size_t outsz)
{
    const char *p = url;
    const char *start;
    size_t n;

    if (!out || outsz == 0)
        return;
    out[0] = 0;
    if (!url)
        return;
    if (strncmp(p, "http://", 7) == 0)
        p += 7;
    else if (strncmp(p, "https://", 8) == 0)
        p += 8;
    start = p;
    while (*p && *p != '/' && *p != ':' && *p != '?')
        p++;
    n = (size_t)(p - start);
    if (n >= outsz)
        n = outsz - 1;
    memcpy(out, start, n);
    out[n] = 0;
}

/* Explicit DNS test, separate from the HTTPS request, so a failure can be
   attributed to resolution rather than TLS/HTTP. Requires the resolver to be
   initialised (ensure_http_stack has run). */
static void dns_test(const char *url)
{
    char host[96];
    unsigned char buf[1024];
    struct in_addr addr;
    int rid = -1;
    int r;

    url_host(url, host, sizeof host);
    if (host[0] == 0) {
        diag("dns: no host in source");
        return;
    }

    r = sceNetResolverCreate(&rid, buf, sizeof buf);
    if (r < 0) {
        diag("dns: sceNetResolverCreate FAILED r=%08x", (unsigned)r);
        return;
    }
    r = sceNetResolverStartNtoA(rid, host, &addr, 5, 1);
    if (r < 0) {
        diag("dns: resolve %s FAILED r=%08x", host, (unsigned)r);
    } else {
        diag("dns: %s -> %u.%u.%u.%u", host,
             (unsigned)(addr.s_addr & 0xff),
             (unsigned)((addr.s_addr >> 8) & 0xff),
             (unsigned)((addr.s_addr >> 16) & 0xff),
             (unsigned)((addr.s_addr >> 24) & 0xff));
    }
    sceNetResolverDelete(rid);
}

/* TEMPORARY (diagnostic): explicit DNS lookup + log for the HTTPS probe. */
void network_dns_check(const char *url)
{
    dns_test(url);
}

/* Enumerate saved network configurations with the utility netparam API and
   return the APCTL profile index of the first saved config, or -1 if none is
   found. The netparam config ID is passed straight to sceNetApctlConnect()
   (no subtraction): real PSP firmware uses the same numbering for both, as in
   MapThis and the PSPSDK resolver sample. The scan covers 1..MAX_NET_CONFIGS
   and does not stop at the first empty slot (configs can be sparse). This
   detects the real saved profile instead of assuming an index. */
static int find_first_profile(void)
{
    int id;
    int found = -1;

    for (id = 1; id <= MAX_NET_CONFIGS; id++) {
        int exists = sceUtilityCheckNetParam(id);
        netData d;

        if (exists != 0) {
            /* 0x80110601 = no such configuration; keep scanning (sparse). */
            diag("profile: config %d absent (r=%08x)", id, (unsigned)exists);
            continue;
        }

        memset(&d, 0, sizeof d);
        if (sceUtilityGetNetParam(id, PSP_NETPARAM_SSID, &d) == 0 &&
            d.asString[0] != 0) {
            diag("profile: config %d ssid=%s -> apctl index %d",
                 id, d.asString, id);
        } else {
            diag("profile: config %d exists -> apctl index %d", id, id);
        }
        if (found < 0)
            found = id;
    }
    return found;
}

/* ---- worker thread (publishes to g_msg only) ---- */
static void do_connect(void)
{
    int state = 0;
    int stateLast = -1;
    int profile;
    int i;
    int sw;
    int r;

    sw = sceWlanGetSwitchState() ? 1 : 0;
    diag("connect: begin switch=%d", sw);
    if (sw == 0) {
        msg_begin();
        g_msg.state = NET_STATE_DISCONNECTED;
        g_msg.error = NET_ERR_SWITCH_OFF;
        g_msg.prog_stage = NET_STAGE_FAILED;
        snprintf(g_msg.status, sizeof g_msg.status,
                 "Wi-Fi switch is OFF - turn it on");
        msg_end();
        return;
    }

    msg_begin();
    g_msg.state = NET_STATE_CONNECTING;
    g_msg.error = NET_ERR_NONE;
    g_msg.prog_stage = NET_STAGE_CONNECTING;
    g_msg.prog_downloaded = 0;
    g_msg.prog_total = 0;
    snprintf(g_msg.status, sizeof g_msg.status, "Connecting to Wi-Fi...");
    msg_end();

    /* Detect the first saved configuration (netparam API) and pass its ID
       straight to sceNetApctlConnect() (no subtraction). If enumeration finds
       nothing, fall back to the first config ID (1). The selected index and the
       real return code are logged; a negative return is reported as a connect
       failure, never as "no saved profile". */
    profile = find_first_profile();
    if (profile < 0) {
        profile = APCTL_PROFILE;
        diag("profile: enumeration found no saved config, using apctl index %d",
             profile);
    }
    diag("connect: using saved profile index %d", profile);
    r = sceNetApctlConnect(profile);
    diag("connect: sceNetApctlConnect(%d) r=%08x", profile, (unsigned)r);
    if (r < 0) {
        int st = 0;
        int sr = sceNetApctlGetState(&st);

        diag("connect: connect failed, getstate r=%08x state=%d (%s)",
             (unsigned)sr, st, apctl_state_name(st));

        /* If the PSP is already associated (e.g. the system connected it),
           treat the connection as up instead of failing. */
        if (sr == 0 && st == PSP_NET_APCTL_STATE_GOT_IP) {
            SceNetApctlInfo info;
            char ip[16];
            int got_ip = 0;

            memset(&info, 0, sizeof info);
            if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0) {
                snprintf(ip, sizeof ip, "%s", info.ip);
                diag("connect: already connected ip=%s", ip);
                got_ip = 1;
            } else {
                snprintf(ip, sizeof ip, "?");
            }
            msg_begin();
            g_msg.state = NET_STATE_CONNECTED;
            g_msg.error = NET_ERR_NONE;
            g_msg.ip_valid = got_ip;
            g_msg.prog_stage = NET_STAGE_COMPLETED;
            snprintf(g_msg.status, sizeof g_msg.status, "Connected (%s)", ip);
            msg_end();
            return;
        }

        /* Genuine failure: report the exact code. Do NOT report "no saved
           profile" - that has not been established. */
        msg_begin();
        g_msg.state = NET_STATE_DISCONNECTED;
        g_msg.error = NET_ERR_CONNECT_FAILED;
        g_msg.prog_stage = NET_STAGE_FAILED;
        snprintf(g_msg.status, sizeof g_msg.status,
                 "Connect failed r=%08x", (unsigned)r);
        msg_end();
        return;
    }

    for (i = 0; i < CONNECT_POLLS; i++) {
        if (g_cancel) {
            diag("connect: cancelled at state=%d (%s)", state,
                 apctl_state_name(state));
            msg_begin();
            g_msg.state = NET_STATE_DISCONNECTED;
            g_msg.error = NET_ERR_CANCELLED;
            g_msg.prog_stage = NET_STAGE_CANCELLED;
            snprintf(g_msg.status, sizeof g_msg.status, "Cancelled");
            msg_end();
            return;
        }
        r = sceNetApctlGetState(&state);
        if (r < 0) {
            diag("connect: sceNetApctlGetState FAILED r=%08x", (unsigned)r);
            break;
        }
        if (state != stateLast) {
            diag("connect: state %d (%s)", state, apctl_state_name(state));
            stateLast = state;
            msg_begin();
            g_msg.state = NET_STATE_CONNECTING;
            g_msg.error = NET_ERR_NONE;
            g_msg.prog_stage = NET_STAGE_CONNECTING;
            snprintf(g_msg.status, sizeof g_msg.status, "Connecting (%s)",
                     apctl_state_name(state));
            msg_end();
        }
        if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            SceNetApctlInfo info;
            char ip[16];
            int got_ip = 0;

            memset(&info, 0, sizeof info);
            r = sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info);
            if (r < 0) {
                diag("connect: sceNetApctlGetInfo(IP) FAILED r=%08x",
                     (unsigned)r);
                snprintf(ip, sizeof ip, "?");
            } else {
                snprintf(ip, sizeof ip, "%s", info.ip);
                diag("connect: GOT_IP ip=%s", ip);
                got_ip = 1;
            }
            msg_begin();
            g_msg.state = NET_STATE_CONNECTED;
            g_msg.error = NET_ERR_NONE;
            g_msg.ip_valid = got_ip;
            g_msg.prog_stage = NET_STAGE_COMPLETED;
            snprintf(g_msg.status, sizeof g_msg.status, "Connected (%s)", ip);
            msg_end();
            return;
        }
        sceKernelDelayThread(CONNECT_POLL_US);
    }

    diag("connect: timeout after %d polls last state=%d (%s)", i, state,
         apctl_state_name(state));
    msg_begin();
    g_msg.state = NET_STATE_DISCONNECTED;
    g_msg.error = NET_ERR_CONNECT_TIMEOUT;
    g_msg.prog_stage = NET_STAGE_FAILED;
    snprintf(g_msg.status, sizeof g_msg.status,
             "Timeout at %s (state %d)", apctl_state_name(state), state);
    msg_end();
}

/* Connect to the first saved Wi-Fi profile on behalf of a refresh. Returns 0
   once GOT_IP, -1 on failure, -2 if cancelled. Publishes no messages; the
   caller owns the stage/status. Reuses the Connect action's profile
   detection. */
static int refresh_connect(void)
{
    int profile;
    int i;
    int r;
    int state = 0;

    profile = find_first_profile();
    if (profile < 0)
        profile = APCTL_PROFILE;
    diag("refresh: connect using profile %d", profile);

    r = sceNetApctlConnect(profile);
    diag("refresh: sceNetApctlConnect(%d) r=%08x", profile, (unsigned)r);
    if (r < 0) {
        int st = 0;
        /* Already associated (e.g. the system or the Connect action did it). */
        if (sceNetApctlGetState(&st) == 0 &&
            st == PSP_NET_APCTL_STATE_GOT_IP) {
            diag("refresh: already connected (GOT_IP)");
            return 0;
        }
        return -1;
    }

    for (i = 0; i < CONNECT_POLLS; i++) {
        if (g_cancel)
            return -2;
        r = sceNetApctlGetState(&state);
        if (r < 0) {
            diag("refresh: sceNetApctlGetState FAILED r=%08x", (unsigned)r);
            return -1;
        }
        if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            SceNetApctlInfo info;
            memset(&info, 0, sizeof info);
            if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0)
                diag("refresh: GOT_IP ip=%s", info.ip);
            else
                diag("refresh: GOT_IP (ip unavailable)");
            return 0;
        }
        sceKernelDelayThread(CONNECT_POLL_US);
    }
    diag("refresh: connect timeout last state=%d", state);
    return -1;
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
    g_msg.prog_stage = NET_STAGE_INIT;
    g_msg.prog_downloaded = 0;
    g_msg.prog_total = 0;
    snprintf(g_msg.status, sizeof g_msg.status, "Initialising networking...");
    msg_end();

    /* HTTP/SSL modules are loaded only now (not at start-up) to keep peak
       memory low. A failure here must not affect basic Wi-Fi. */
    if (ensure_http_stack() != 0) {
        diag("refresh: http stack unavailable err=%08x", (unsigned)g_http_err);
        msg_begin();
        g_msg.state = NET_STATE_REFRESH_FAILED;
        g_msg.error = NET_ERR_INIT;
        g_msg.stage_ready = 0;
        g_msg.prog_stage = NET_STAGE_FAILED;
        snprintf(g_msg.status, sizeof g_msg.status,
                 "HTTP/SSL init failed %08x", (unsigned)g_http_err);
        msg_end();
        return;
    }

    /* Phase 2: connect to Wi-Fi (no-op if already associated). */
    publish_stage(NET_STAGE_CONNECTING, "Connecting to Wi-Fi...");
    r = refresh_connect();
    if (r != 0) {
        msg_begin();
        g_msg.state = NET_STATE_REFRESH_FAILED;
        g_msg.stage_ready = 0;
        if (r == -2) {
            g_msg.error = NET_ERR_CANCELLED;
            g_msg.prog_stage = NET_STAGE_CANCELLED;
            snprintf(g_msg.status, sizeof g_msg.status, "Cancelled");
            diag("refresh: cancelled during connect");
        } else {
            g_msg.error = NET_ERR_CONNECT_FAILED;
            g_msg.prog_stage = NET_STAGE_FAILED;
            snprintf(g_msg.status, sizeof g_msg.status,
                     "Wi-Fi connection failed");
            diag("refresh: connect failed");
        }
        msg_end();
        return;
    }

    /* Phase 3: resolve the hostname (explicit, separate from the request). */
    publish_stage(NET_STAGE_RESOLVING, "Resolving server...");
    dns_test(g_net.source);
    log_clock();

    /* Phase 4: establish the secure connection. The TLS handshake happens
       inside sceHttpSendRequest; the first byte-progress callback then moves
       the stage to DOWNLOADING (phase 5). */
    snprintf(tmp, sizeof tmp, "%s%s", g_base_dir, NET_REFRESH_TMP);
    g_last_prog_bytes = 0;
    publish_stage(NET_STAGE_HTTPS_INIT, "Establishing secure connection...");
    r = catalogue_sync_download(g_net.source, tmp, &g_cancel, &lines, &status,
                                on_download_progress, NULL);
    diag("refresh: download r=%d http=%d lines=%d", r, status, lines);

    if (r != 0) {
        msg_begin();
        g_msg.state = NET_STATE_REFRESH_FAILED;
        g_msg.error = (NetError)(-r);
        g_msg.stage_ready = 0;
        if (r == -NET_ERR_CANCELLED) {
            g_msg.prog_stage = NET_STAGE_CANCELLED;
            snprintf(g_msg.status, sizeof g_msg.status, "Cancelled");
            diag("refresh: cancelled during download, temp removed");
        } else {
            g_msg.prog_stage = NET_STAGE_FAILED;
            snprintf(g_msg.status, sizeof g_msg.status,
                     "Refresh failed (err %d)", -r);
        }
        msg_end();
        return;
    }

    /* Download complete: the body has been counted/validated structurally.
       Hand the staged file to the UI thread for the bounded import. */
    msg_begin();
    g_msg.state = NET_STATE_REFRESHING;
    g_msg.error = NET_ERR_NONE;
    g_msg.stage_ready = 1;
    g_msg.stage_id = ++g_stage_counter;
    g_msg.prog_stage = NET_STAGE_VALIDATING;
    snprintf(g_msg.stage_path, sizeof g_msg.stage_path, "%s", tmp);
    g_msg.stage_lines = lines;
    g_msg.stage_status = status;
    snprintf(g_msg.status, sizeof g_msg.status,
             "Validating %d records...", lines);
    msg_end();
    diag("refresh: staged lines=%d id=%d", lines, g_msg.stage_id);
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
            else if (job == 3) {
                diag("probe: worker begin");
                if (ensure_http_stack() != 0)
                    diag("probe: http stack unavailable %08x",
                         (unsigned)g_http_err);
                else
                    https_probe_run(&g_cancel);
                diag("probe: worker end");
            } else if (job == 4) {
                diag("download: worker begin");
                if (ensure_http_stack() != 0)
                    diag("download: http stack unavailable %08x",
                         (unsigned)g_http_err);
                else
                    do_download();
                diag("download: worker end");
            }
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
        g_import_base = catalogue_count();   /* for rollback on cancel */
        memset(&g_cur_stats, 0, sizeof g_cur_stats);
        g_cur_stats.http_status = g_stage_status;
        g_net.state = NET_STATE_REFRESHING;
        g_net.prog_stage = NET_STAGE_IMPORTING;
        g_net.prog_records_total = g_stage_lines;   /* 0 = unknown */
        g_net.prog_records_done = 0;
        set_status("Importing catalogue...");
        diag("import: begin base=%d total=%d", g_import_base,
             g_stage_lines);
    }
    if (!g_importing)
        return;

    r = catalogue_sync_import(g_stage_path, IMPORT_BATCH, &g_cur_stats,
                              &done, &g_cancel);
    g_net.prog_records_done = g_cur_stats.retrieved;

    if (r != 0) {
        catalogue_sync_close();
        catalogue_sync_remove(g_stage_path);
        g_importing = 0;
        g_stage_ready = 0;
        if (r == -NET_ERR_CANCELLED) {
            /* Transactional rollback: drop the records appended by this import
               so a cancelled import never leaves a partial catalogue. */
            catalogue_truncate(g_import_base);
            g_net.state = NET_STATE_REFRESH_FAILED;
            g_net.error = NET_ERR_CANCELLED;
            g_net.prog_stage = NET_STAGE_CANCELLED;
            set_status("Cancelled - catalogue unchanged");
            diag("import: cancelled, rolled back to %d records",
                 g_import_base);
        } else {
            catalogue_truncate(g_import_base);
            g_net.state = NET_STATE_REFRESH_FAILED;
            g_net.error = (NetError)(-r);
            g_net.prog_stage = NET_STAGE_FAILED;
            set_status("Import failed (err %d)", -r);
            diag("import: failed r=%d, rolled back to %d records", -r,
                 g_import_base);
        }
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
        g_net.prog_stage = NET_STAGE_COMPLETED;
        g_net.prog_records_done = g_cur_stats.retrieved;
        g_net.last_refresh_time = now_seconds();
        g_net.last_refresh_valid = 1;
        g_net.catalogue_count = catalogue_count();
        save_net_config();
        set_status("Refresh complete: +%d, %d dup, %d bad",
                   g_cur_stats.added, g_cur_stats.updated,
                   g_cur_stats.rejected);
        diag("import: complete +%d dup=%d bad=%d count=%d",
             g_cur_stats.added, g_cur_stats.updated, g_cur_stats.rejected,
             g_net.catalogue_count);
    }
}

/* ---- public API ---- */
void network_init(void)
{
    int ok = 1;
    int r;

    memset(&g_net, 0, sizeof g_net);
    memset(&g_msg, 0, sizeof g_msg);
    g_initmask = 0;
    g_modmask = 0;
    g_http_initmask = 0;
    g_http_modmask = 0;
    g_http_ready = 0;
    g_http_err = 0;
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
    g_import_base = 0;
    g_last_prog_bytes = 0;

    companion_init();
    dl_init();

    g_net.state = NET_STATE_DISCONNECTED;
    g_net.error = NET_ERR_NONE;
    g_net.wlan_switch_on = sceWlanGetSwitchState() ? 1 : 0;
    snprintf(g_net.source, sizeof g_net.source, "%s", DEFAULT_SOURCE);

    load_net_config();
    g_net.catalogue_count = catalogue_count();

    /* If the companion is enabled, the catalogue source is the companion's
       local HTTP URL, not the direct HTTPS source (which the PSP cannot
       reach). If the companion is enabled but no IP is set, companion_source_url()
       returns -1 and we keep the existing source; the UI will report an error
       on refresh. */
    {
        char companion_source[sizeof g_net.source];
        if (companion_source_url(companion_source, sizeof companion_source) == 0)
            snprintf(g_net.source, sizeof g_net.source, "%s", companion_source);
    }

    diag("init: begin switch=%d source=%s", g_net.wlan_switch_on, g_net.source);
    log_mem("start");
    log_clock();

    /* Core modules only (COMMON, INET). HTTP/SSL are deferred to refresh. */
    r = load_core_modules();
    if (r != 0) {
        g_net.error = NET_ERR_INIT;
        set_status("init failed: core module %08x", (unsigned)r);
        g_inited = 1;   /* allow clean partial shutdown */
        return;
    }

    /* Report the largest free block against the pool we are about to request,
       so an allocation failure can be interpreted (not hidden). */
    log_mem("before sceNetInit");
    {
        unsigned int maxb = (unsigned int)sceKernelMaxFreeMemSize();
        if (maxb < NET_POOL_SIZE)
            diag("init: WARN maxblock %u < net pool %u", maxb,
                 (unsigned int)NET_POOL_SIZE);
    }

    r = sceNetInit(NET_POOL_SIZE, 0x20, 0x1000, 0x20, 0x1000);
    if (r < 0) { ok = 0; diag("init: sceNetInit FAILED r=%08x", (unsigned)r); }
    else { g_initmask |= INIT_NET; log_mem("after sceNetInit"); }

    if (ok) {
        r = sceNetInetInit();
        if (r < 0) { ok = 0; diag("init: sceNetInetInit FAILED r=%08x", (unsigned)r); }
        else g_initmask |= INIT_INET;
    }

    if (ok) {
        r = sceNetApctlInit(APCTL_STACK, APCTL_PRIO);
        if (r < 0) { ok = 0; diag("init: sceNetApctlInit FAILED r=%08x", (unsigned)r); }
        else g_initmask |= INIT_APCTL;
    }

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
        log_mem("init failed");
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

    /* HTTP/SSL are loaded on demand at refresh time; Connect is ready now. */
    if (!g_net.wlan_switch_on) {
        g_net.error = NET_ERR_SWITCH_OFF;
        set_status("Wi-Fi switch is off");
    } else {
        set_status("Disconnected");
    }
    log_mem("init done");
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

    companion_shutdown();
    dl_shutdown();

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

    /* Lazy HTTP(S) stack (worker is gone, safe to tear down). */
    if (g_http_initmask & INIT_HTTPS)    sceHttpsEnd();
    if (g_http_initmask & INIT_SSL)      sceSslEnd();
    if (g_http_initmask & INIT_HTTP)     sceHttpEnd();
    if (g_http_initmask & INIT_RESOLVER) sceNetResolverTerm();
    g_http_initmask = 0;

    if (g_initmask & INIT_APCTL)    sceNetApctlTerm();
    if (g_initmask & INIT_INET)     sceNetInetTerm();
    if (g_initmask & INIT_NET)      sceNetTerm();
    g_initmask = 0;

    /* Unload lazy modules in reverse first, then the core modules. */
    for (i = MOD_SSL; i >= MOD_PARSEURI; i--) {
        if (!(g_http_modmask & (1u << i)))
            continue;
        r = sceUtilityUnloadNetModule(g_mods[i].net);
        if (r != 0 && r != SCE_ERROR_NET_MODULE_NOT_LOADED)
            sceUtilityUnloadModule(g_mods[i].psp);
    }
    g_http_modmask = 0;
    g_http_ready = 0;

    for (i = MOD_INET; i >= MOD_COMMON; i--) {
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
        g_net.ip_address_valid =
            (m.state == NET_STATE_CONNECTED) ? m.ip_valid : 0;
        snprintf(g_net.status, sizeof g_net.status, "%s", m.status);
        g_net.prog_stage = m.prog_stage;
        g_net.prog_downloaded = m.prog_downloaded;
        g_net.prog_total = m.prog_total;
        if (m.stage_ready && m.stage_id != g_last_stage_id) {
            g_last_stage_id = m.stage_id;
            g_stage_ready = 1;
            g_stage_lines = m.stage_lines;
            g_stage_status = m.stage_status;
            snprintf(g_stage_path, sizeof g_stage_path, "%s", m.stage_path);
        }
    }

    pump_import();
    dl_pump();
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
    g_net.prog_stage = NET_STAGE_CONNECTING;
    g_net.prog_downloaded = 0;
    g_net.prog_total = 0;
    g_net.prog_records_done = 0;
    g_net.prog_records_total = 0;
    g_net.prog_percent = 0;
    g_net.prog_indeterminate = 0;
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
    g_net.prog_stage = NET_STAGE_INIT;
    g_net.prog_downloaded = 0;
    g_net.prog_total = 0;
    g_net.prog_records_done = 0;
    g_net.prog_records_total = 0;
    g_net.prog_percent = 0;
    g_net.prog_indeterminate = 0;
    g_last_prog_bytes = 0;

    /* Companion mode requires a configured IP address. */
    if (companion_is_enabled()) {
        char companion_source[256];
        if (companion_source_url(companion_source, sizeof companion_source) != 0) {
            set_status("Companion IP not set");
            state_set_status("Companion IP not set");
            g_net.state = NET_STATE_REFRESH_FAILED;
            g_net.error = NET_ERR_INIT;
            g_net.prog_stage = NET_STAGE_FAILED;
            diag("refresh: companion enabled but no IP configured");
            return;
        }
    }

    set_status("Starting refresh...");
    state_set_status("Starting refresh...");
    g_job = 2;
}

/* TEMPORARY (diagnostic): run the HTTPS probe on the worker thread. */
void network_probe(void)
{
    diag("ui: probe pressed inited=%d thid=%d job=%d busy=%d", g_inited,
         g_worker_thid, g_job, g_worker_busy);

    if (!g_inited || g_worker_thid < 0) {
        state_set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy || g_importing || g_stage_ready) {
        set_status("Busy - a network operation is running");
        state_set_status("Busy");
        return;
    }

    g_cancel = 0;
    set_status("Running HTTPS diagnostic...");
    state_set_status("Running HTTPS diagnostic...");
    g_job = 3;
}

void network_cancel(void)
{
    int active = (g_job || g_worker_busy || g_importing || g_stage_ready);

    diag("ui: cancel pressed active=%d job=%d busy=%d imp=%d stage=%d",
         active, g_job, g_worker_busy, g_importing, g_stage_ready);

    if (!g_inited || g_worker_thid < 0 || !active) {
        set_status("Nothing to cancel");
        state_set_status("Nothing to cancel");
        return;
    }

    /* The worker/UI observe g_cancel at their next checkpoint, stop reads,
       close HTTP/TLS, and clean up the staged file. */
    g_cancel = 1;
    set_status("Cancelling...");
    state_set_status("Cancelling...");
}

int network_is_active(void)
{
    if (!g_inited)
        return 0;
    return (g_job || g_worker_busy || g_importing || g_stage_ready ||
            g_net.state == NET_STATE_CONNECTING ||
            g_net.state == NET_STATE_REFRESHING);
}

void network_get_status(NetStatus *out)
{
    if (out)
        *out = g_net;
}

void network_set_source(const char *url)
{
    if (url)
        snprintf(g_net.source, sizeof g_net.source, "%s", url);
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

const char *network_stage_name(NetStage s)
{
    switch (s) {
    case NET_STAGE_IDLE:        return "Idle";
    case NET_STAGE_INIT:        return "Initialising networking";
    case NET_STAGE_CONNECTING:  return "Connecting to Wi-Fi";
    case NET_STAGE_RESOLVING:   return "Resolving server";
    case NET_STAGE_HTTPS_INIT:  return "Establishing secure connection";
    case NET_STAGE_DOWNLOADING: return "Downloading catalogue";
    case NET_STAGE_VALIDATING:  return "Validating catalogue";
    case NET_STAGE_IMPORTING:   return "Importing entries";
    case NET_STAGE_COMPLETED:   return "Completed";
    case NET_STAGE_FAILED:      return "Failed";
    case NET_STAGE_CANCELLED:   return "Cancelled";
    default:                    return "Unknown";
    }
}

/* Overall weighted progress across the whole refresh. Phase weights sum to
   100: init 5, connect 15, resolve 10, TLS 15, download 30, validate 5,
   import 15, complete 5. Within download/import a measured fraction is added;
   otherwise the phase contributes only its completed predecessors (honest
   milestone, never a timer). Returns -1 once failed/cancelled so the caller
   freezes the last value. */
int network_overall_percent(void)
{
    int base;
    int weight;
    int frac = 0;

    switch (g_net.prog_stage) {
    case NET_STAGE_IDLE:        return 0;
    case NET_STAGE_INIT:        base = 0;  weight = 5;  break;
    case NET_STAGE_CONNECTING:  base = 5;  weight = 15; break;
    case NET_STAGE_RESOLVING:   base = 20; weight = 10; break;
    case NET_STAGE_HTTPS_INIT:  base = 30; weight = 15; break;
    case NET_STAGE_DOWNLOADING:
        base = 45; weight = 30;
        if (g_net.prog_total > 0)
            frac = (int)((g_net.prog_downloaded * 100u) / g_net.prog_total);
        break;
    case NET_STAGE_VALIDATING:  base = 75; weight = 5;  break;
    case NET_STAGE_IMPORTING:
        base = 80; weight = 15;
        if (g_net.prog_records_total > 0 && g_net.prog_records_done > 0)
            frac = (g_net.prog_records_done * 100) / g_net.prog_records_total;
        break;
    case NET_STAGE_COMPLETED:   return 100;
    case NET_STAGE_FAILED:
    case NET_STAGE_CANCELLED:   return -1;
    default:                    return 0;
    }

    if (frac > 100)
        frac = 100;
    if (frac < 0)
        frac = 0;
    return base + (weight * frac) / 100;
}

int network_job_get(void)
{
    return g_job;
}

void network_job_set(int job)
{
    g_job = job;
}

int network_cancel_get(void)
{
    return g_cancel;
}

void network_cancel_set(int val)
{
    g_cancel = val;
}

int *network_cancel_ptr(void)
{
    return &g_cancel;
}