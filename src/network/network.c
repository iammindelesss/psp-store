/*
 * PSP Store - networking subsystem implementation.
 *
 * A single reusable worker thread performs the slow operations (Wi-Fi
 * association and catalogue refresh). The main/render thread only starts jobs
 * and reads the g_net snapshot, so the UI never blocks on the network.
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
#define DEFAULT_SOURCE    "https://pspdev.github.io/homebrew/pkgi.txt"

#define CONNECT_POLLS     600   /* 600 * 50ms = 30s association timeout */
#define CONNECT_POLL_US   (50 * 1000)
#define WORKER_STACK      0x4000
#define WORKER_PRIO       0x11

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
static volatile int g_job;       /* 0 none, 1 connect, 2 refresh */
static volatile int g_cancel;

NetStatus g_net;

/* ---- helpers ---- */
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

/* ---- worker thread ---- */
static void do_connect(void)
{
    int state = 0;
    int i;

    g_net.error = NET_ERR_NONE;

    if (sceWlanGetSwitchState() == 0) {
        g_net.wlan_switch_on = 0;
        g_net.ip_address_valid = 0;
        g_net.state = NET_STATE_DISCONNECTED;
        g_net.error = NET_ERR_SWITCH_OFF;
        set_status("Wi-Fi switch is off");
        return;
    }
    g_net.wlan_switch_on = 1;

    g_net.state = NET_STATE_CONNECTING;
    set_status("Connecting to Wi-Fi...");

    /* Connect using the first profile saved on the device (index 0). */
    if (sceNetApctlConnect(0) < 0) {
        g_net.state = NET_STATE_DISCONNECTED;
        g_net.error = NET_ERR_NO_PROFILE;
        set_status("No saved Wi-Fi profile");
        return;
    }

    for (i = 0; i < CONNECT_POLLS; i++) {
        if (g_cancel) {
            g_net.state = NET_STATE_DISCONNECTED;
            g_net.error = NET_ERR_CANCELLED;
            set_status("Cancelled");
            return;
        }
        if (sceNetApctlGetState(&state) < 0)
            break;
        if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            g_net.state = NET_STATE_CONNECTED;
            g_net.ip_address_valid = 1;
            g_net.error = NET_ERR_NONE;
            set_status("Connected");
            return;
        }
        sceKernelDelayThread(CONNECT_POLL_US);
    }

    g_net.state = NET_STATE_DISCONNECTED;
    g_net.ip_address_valid = 0;
    g_net.error = NET_ERR_CONNECT_TIMEOUT;
    set_status("Connection timed out");
}

static void do_refresh(void)
{
    SyncStats st;
    int r;

    g_net.error = NET_ERR_NONE;

    if (g_net.state != NET_STATE_CONNECTED || !g_net.ip_address_valid) {
        do_connect();
        if (g_net.state != NET_STATE_CONNECTED) {
            g_net.state = NET_STATE_REFRESH_FAILED;
            set_status("Refresh failed: not connected");
            return;
        }
    }

    g_net.state = NET_STATE_REFRESHING;
    set_status("Refreshing catalogue...");

    memset(&st, 0, sizeof st);
    r = catalogue_sync_refresh(g_net.source, &st, &g_cancel);

    g_net.entries_retrieved = st.retrieved;
    g_net.entries_added      = st.added;
    g_net.entries_updated    = st.updated;
    g_net.entries_rejected   = st.rejected;

    if (r == 0) {
        g_net.state = NET_STATE_REFRESH_COMPLETE;
        g_net.error = NET_ERR_NONE;
        g_net.last_refresh_time = now_seconds();
        g_net.last_refresh_valid = 1;
        g_net.catalogue_count = catalogue_count();
        save_net_config();
        set_status("Refresh complete: +%d, %d dup, %d bad",
                   st.added, st.updated, st.rejected);
    } else {
        g_net.state = NET_STATE_REFRESH_FAILED;
        g_net.error = (NetError)(-r);
        set_status("Refresh failed (err %d)", -r);
    }
}

static int worker_thread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;

    while (g_worker_run) {
        int job = g_job;
        if (job) {
            g_job = 0;
            g_cancel = 0;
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
    return 0;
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

    memset(&g_net, 0, sizeof g_net);
    g_initmask = 0;
    g_inited = 0;
    g_worker_thid = -1;
    g_job = 0;
    g_cancel = 0;
    g_worker_busy = 0;

    g_net.state = NET_STATE_DISCONNECTED;
    g_net.error = NET_ERR_NONE;
    g_net.wlan_switch_on = sceWlanGetSwitchState() ? 1 : 0;
    snprintf(g_net.source, sizeof g_net.source, "%s", DEFAULT_SOURCE);

    load_net_config();
    g_net.catalogue_count = catalogue_count();

    for (i = 0; i < (int)(sizeof mods / sizeof mods[0]); i++) {
        int r = sceUtilityLoadModule(mods[i]);
        if (r < 0 && r != SCE_ERROR_MODULE_ALREADY_LOADED) {
            ok = 0;
            break;
        }
    }
    if (!ok) {
        g_net.error = NET_ERR_INIT;
        set_status("Network modules unavailable");
        g_inited = 1;   /* still allow a clean (partial) shutdown */
        return;
    }

    if (sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000) < 0) ok = 0;
    else g_initmask |= INIT_NET;

    if (ok && sceNetInetInit() < 0) ok = 0;
    else if (ok) g_initmask |= INIT_INET;

    if (ok && sceNetApctlInit(0x1000, 0x20) < 0) ok = 0;
    else if (ok) g_initmask |= INIT_APCTL;

    if (ok && sceNetResolverInit() < 0) ok = 0;
    else if (ok) g_initmask |= INIT_RESOLVER;

    if (ok && sceHttpInit(0x20000) < 0) ok = 0;
    else if (ok) g_initmask |= INIT_HTTP;

    if (ok && sceSslInit(0x28000) < 0) ok = 0;
    else if (ok) g_initmask |= INIT_SSL;

    if (ok && sceHttpsInit(0, 0, 0, 0) < 0) ok = 0;
    else if (ok) g_initmask |= INIT_HTTPS;

    if (ok)
        sceHttpsLoadDefaultCert(0, 0);   /* verification stays at default */

    g_inited = 1;

    if (!ok || !(g_initmask & INIT_HTTP)) {
        g_net.error = NET_ERR_INIT;
        set_status("Network init failed");
        return;
    }

    /* Start the single reusable worker thread. */
    g_worker_run = 1;
    g_worker_thid = sceKernelCreateThread("net_worker", worker_thread,
                                          WORKER_PRIO, WORKER_STACK, 0, NULL);
    if (g_worker_thid >= 0) {
        sceKernelStartThread(g_worker_thid, 0, NULL);
    } else {
        g_worker_thid = -1;
        g_net.error = NET_ERR_INIT;
        set_status("Network worker unavailable");
        return;
    }

    if (!g_net.wlan_switch_on) {
        g_net.error = NET_ERR_SWITCH_OFF;
        set_status("Wi-Fi switch is off");
    } else {
        set_status("Disconnected");
    }
}

void network_shutdown(void)
{
    int tries;

    if (!g_inited)
        return;

    /* Ask the worker to stop and wait briefly for it to notice. */
    g_cancel = 1;
    g_worker_run = 0;
    if (g_worker_thid >= 0) {
        tries = 80;   /* up to ~4s */
        while (tries-- > 0 && g_worker_busy)
            sceKernelDelayThread(50 * 1000);
        sceKernelTerminateThread(g_worker_thid);
        sceKernelDeleteThread(g_worker_thid);
        g_worker_thid = -1;
    }

    if (g_initmask & INIT_HTTPS)   sceHttpsEnd();
    if (g_initmask & INIT_SSL)     sceSslEnd();
    if (g_initmask & INIT_HTTP)    sceHttpEnd();
    if (g_initmask & INIT_RESOLVER) sceNetResolverTerm();
    if (g_initmask & INIT_APCTL)   sceNetApctlTerm();
    if (g_initmask & INIT_INET)    sceNetInetTerm();
    if (g_initmask & INIT_NET)     sceNetTerm();
    g_initmask = 0;

    /* Unload modules in reverse order; ignore failures. */
    sceUtilityUnloadModule(PSP_MODULE_NET_SSL);
    sceUtilityUnloadModule(PSP_MODULE_NET_HTTP);
    sceUtilityUnloadModule(PSP_MODULE_NET_PARSEHTTP);
    sceUtilityUnloadModule(PSP_MODULE_NET_PARSEURI);
    sceUtilityUnloadModule(PSP_MODULE_NET_INET);
    sceUtilityUnloadModule(PSP_MODULE_NET_COMMON);

    g_inited = 0;
}

void network_poll(void)
{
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
}

void network_connect(void)
{
    if (!g_inited || g_worker_thid < 0) {
        set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy)
        return;   /* already busy */
    g_job = 1;
}

void network_disconnect(void)
{
    if (!g_inited || g_worker_thid < 0) {
        set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy) {
        set_status("Busy");
        return;
    }
    if (g_net.state == NET_STATE_CONNECTED) {
        sceNetApctlDisconnect();
        g_net.state = NET_STATE_DISCONNECTED;
        g_net.ip_address_valid = 0;
        g_net.error = NET_ERR_NONE;
        set_status("Disconnected");
    } else {
        set_status("Not connected");
    }
}

void network_refresh(void)
{
    if (!g_inited || g_worker_thid < 0) {
        set_status("Network unavailable");
        return;
    }
    if (g_job || g_worker_busy)
        return;   /* already busy */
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