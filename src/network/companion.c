/*
 * PSP Store - PC companion client implementation.
 *
 * Reuses the existing http_get() (plain HTTP over sceHttp) to talk to the
 * companion running on the user's PC. Certificate verification is irrelevant
 * here because the companion is local HTTP, not HTTPS.
 */
#include <stdio.h>
#include <string.h>

#include <psphttp.h>

#include "core/config.h"
#include "core/state.h"
#include "network/companion.h"
#include "network/http.h"
#include "network/network.h"

/* Config file key names (appended to net.cfg). */
#define CFG_COMPANION_IP    "companion_ip="
#define CFG_COMPANION_EN    "companion_enabled="

static char g_companion_ip[64] = "";
static int  g_companion_enabled = 0;

/* net.cfg lives next to the EBOOT (same name as in network.c). */
#define COMPANION_NET_CFG "net.cfg"

/* ---- config persistence (appended to net.cfg) ---- */

static void companion_path(char *path, int pathsz)
{
    snprintf(path, pathsz, "%s%s", g_base_dir, COMPANION_NET_CFG);
}

static int companion_load_config(void)
{
    char path[300];
    FILE *f;
    char line[160];

    companion_path(path, sizeof path);
    f = fopen(path, "r");
    if (!f)
        return 0;

    while (fgets(line, sizeof line, f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl)
            *nl = 0;
        if (strncmp(line, CFG_COMPANION_IP, sizeof CFG_COMPANION_IP - 1) == 0) {
            const char *v = line + (sizeof CFG_COMPANION_IP - 1);
            snprintf(g_companion_ip, sizeof g_companion_ip, "%.*s",
                     (int)sizeof g_companion_ip - 1, v);
        } else if (strncmp(line, CFG_COMPANION_EN, sizeof CFG_COMPANION_EN - 1) == 0) {
            const char *v = line + (sizeof CFG_COMPANION_EN - 1);
            g_companion_enabled = (v[0] == '1');
        }
    }
    fclose(f);
    return 0;
}

static int companion_save_config(void)
{
    char path[300];
    FILE *f;

    companion_path(path, sizeof path);
    f = fopen(path, "a");
    if (!f)
        return -1;
    fprintf(f, "%s%s\n", CFG_COMPANION_IP, g_companion_ip);
    fprintf(f, "%s%d\n", CFG_COMPANION_EN, g_companion_enabled ? 1 : 0);
    fclose(f);
    return 0;
}

/* ---- public API ---- */

void companion_init(void)
{
    companion_load_config();
}

void companion_shutdown(void)
{
    companion_save_config();
}

void companion_get_ip(char *buf, int bufsz)
{
    if (buf && bufsz > 0)
        snprintf(buf, (size_t)bufsz, "%s", g_companion_ip);
}

void companion_set_ip(const char *ip)
{
    if (ip)
        snprintf(g_companion_ip, sizeof g_companion_ip, "%s", ip);
    else
        g_companion_ip[0] = 0;
}

int companion_is_enabled(void)
{
    return g_companion_enabled;
}

void companion_set_enabled(int enabled)
{
    g_companion_enabled = enabled ? 1 : 0;
}

int companion_source_url(char *buf, int bufsz)
{
    if (!buf || bufsz <= 0)
        return -1;

    if (g_companion_enabled) {
        if (g_companion_ip[0] == 0)
            return -1;   /* enabled but no IP configured */
        snprintf(buf, (size_t)bufsz,
                 "http://%s:%d/api/catalogue",
                 g_companion_ip, COMPANION_PORT);
    } else {
        snprintf(buf, (size_t)bufsz, "%s", DEFAULT_SOURCE);
    }
    return 0;
}

int companion_download_url(const char *entry_id, char *buf, int bufsz)
{
    if (!buf || bufsz <= 0 || !entry_id || entry_id[0] == 0)
        return -1;
    if (!g_companion_enabled || g_companion_ip[0] == 0)
        return -1;
    snprintf(buf, (size_t)bufsz,
             "http://%s:%d/api/download?id=%s",
             g_companion_ip, COMPANION_PORT, entry_id);
    return 0;
}

/* ---- HTTP client helpers (worker thread context) ---- */

typedef struct {
    char *buf;
    int   bufsz;
    int   total;
} CompanionCtx;

static int companion_write(const unsigned char *data, int len, void *vctx)
{
    CompanionCtx *c = (CompanionCtx *)vctx;
    int space = c->bufsz - c->total - 1;
    if (space <= 0)
        return -1;   /* buffer full */
    if (len > space)
        len = space;
    memcpy(c->buf + c->total, data, (size_t)len);
    c->total += len;
    c->buf[c->total] = 0;
    return 0;
}

static int companion_http_get(const char *url, char *out, int outsz)
{
    CompanionCtx c;
    int status = 0;
    int r;

    c.buf = out;
    c.bufsz = outsz;
    c.total = 0;
    out[0] = 0;

    r = http_get(url, companion_write, &c, 15, NULL, &status, NULL, NULL);
    if (r != 0)
        return r;   /* negative NET_ERR_* */
    if (status < 200 || status >= 300)
        return -NET_ERR_BAD_RESPONSE;
    return 0;
}

int companion_discover(char *out, int outsz)
{
    char url[256];
    int r;

    if (!g_companion_enabled || g_companion_ip[0] == 0)
        return -1;
    snprintf(url, sizeof url,
             "http://%s:%d/api/discovery",
             g_companion_ip, COMPANION_PORT);
    r = companion_http_get(url, out, outsz);
    return r;
}

int companion_status(char *out, int outsz)
{
    char url[256];
    int r;

    if (!g_companion_enabled || g_companion_ip[0] == 0)
        return -1;
    snprintf(url, sizeof url,
             "http://%s:%d/api/status",
             g_companion_ip, COMPANION_PORT);
    r = companion_http_get(url, out, outsz);
    return r;
}
