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

/* ---- IPv4 validation ---- */

/* Return 1 if str is a valid dotted-decimal IPv4 address, 0 otherwise.
   Each octet must be 0-255, no leading zeros except for "0" itself. */
static int is_valid_ipv4(const char *str)
{
    int octets = 0;
    int octet_val = 0;
    int octet_digits = 0;
    const char *p;

    if (!str || str[0] == 0)
        return 0;

    for (p = str; ; p++) {
        char c = *p;
        if (c >= '0' && c <= '9') {
            if (octet_digits >= 3)
                return 0;   /* more than 3 digits in an octet */
            octet_val = octet_val * 10 + (c - '0');
            octet_digits++;
            if (octet_val > 255)
                return 0;
        } else if (c == '.') {
            if (octet_digits == 0)
                return 0;   /* empty octet */
            octets++;
            if (octets >= 4)
                return 0;   /* more than 4 octets */
            octet_val = 0;
            octet_digits = 0;
        } else if (c == 0) {
            if (octet_digits == 0)
                return 0;   /* trailing dot or empty last octet */
            octets++;
            break;
        } else {
            return 0;   /* invalid character */
        }
    }
    return octets == 4;
}

/* ---- config persistence (written to net.cfg) ---- */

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
            if (is_valid_ipv4(v))
                snprintf(g_companion_ip, sizeof g_companion_ip, "%s", v);
            else
                g_companion_ip[0] = 0;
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
    char lines[4][160];
    int i;

    companion_path(path, sizeof path);

    /* Read existing net.cfg so we preserve network settings (source,
       last_refresh) that network.c writes to the same file. */
    f = fopen(path, "r");
    if (f) {
        char line[160];
        int n = 0;
        while (fgets(line, sizeof line, f) && n < 4) {
            char *nl = strpbrk(line, "\r\n");
            if (nl)
                *nl = 0;
            /* Skip companion keys - we'll rewrite them below. */
            if (strncmp(line, CFG_COMPANION_IP, sizeof CFG_COMPANION_IP - 1) == 0)
                continue;
            if (strncmp(line, CFG_COMPANION_EN, sizeof CFG_COMPANION_EN - 1) == 0)
                continue;
            snprintf(lines[n], sizeof lines[n], "%s", line);
            n++;
        }
        fclose(f);
    }

    f = fopen(path, "w");
    if (!f)
        return -1;

    /* Write preserved non-companion lines first. */
    for (i = 0; i < 4 && lines[i][0]; i++)
        fprintf(f, "%s\n", lines[i]);

    /* Write updated companion settings. */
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

/* Validate a dotted-decimal IPv4 address. Returns 1 if valid, 0 otherwise. */
int companion_validate_ip(const char *ip)
{
    return is_valid_ipv4(ip);
}

void companion_set_ip(const char *ip)
{
    if (ip && is_valid_ipv4(ip))
        snprintf(g_companion_ip, sizeof g_companion_ip, "%s", ip);
    else
        g_companion_ip[0] = 0;

    /* Persist immediately so the IP survives even without a clean shutdown. */
    companion_save_config();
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
