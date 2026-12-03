/*
 * PSP Store - TEMPORARY HTTPS diagnostic probe (implementation).
 *
 * Tests a small, fixed set of legitimate public HTTPS endpoints that differ in
 * TLS version support and certificate chain, and logs the exact result of each
 * so the 0x80431075 failure can be attributed on real hardware. No production
 * URL or refresh path is touched. No credentials or secrets are logged.
 */
#include <stdio.h>
#include <string.h>

#include <psphttp.h>

#include "network/network.h"
#include "network/http.h"
#include "network/https_probe.h"

/* Candidate endpoints (all legitimate, publicly trusted):
 *   0: production baseline (GitHub Pages; modern TLS, ISRG Root X1)
 *   1: IANA example host (modern TLS, public root)
 *   2: DigiCert (DigiCert Global Root; modern TLS)
 *   3: badssl TLS-1.0 endpoint, explicit port 1010 (accepts only TLS 1.0)
 *   4: badssl TLS-1.1 endpoint, explicit port 1011 (accepts only TLS 1.1)
 *   5: badssl TLS-1.2 endpoint, explicit port 1012 (accepts only TLS 1.2)
 *   6: badssl untrusted-root endpoint (exercises certificate-chain rejection)
 *
 * The badssl version endpoints REQUIRE their explicit ports (1010/1011/1012);
 * on the default 443 they do not isolate a single TLS version. This probe
 * connects with the explicit port (sceHttpCreateConnection + port argument),
 * NOT the ...WithURL variants, and logs the actual TCP destination port so the
 * log proves the port was honoured rather than silently falling back to 443.
 */
static const char *const g_probe_urls[] = {
    "https://pspdev.github.io/homebrew/pkgi.txt",
    "https://example.com/",
    "https://www.digicert.com/",
    "https://tls-v1-0.badssl.com:1010/",
    "https://tls-v1-1.badssl.com:1011/",
    "https://tls-v1-2.badssl.com:1012/",
    "https://untrusted-root.badssl.com/",
};
#define PROBE_COUNT ((int)(sizeof(g_probe_urls) / sizeof(g_probe_urls[0])))

typedef struct {
    unsigned long bytes;
    int send_rc;     /* sceHttpSendRequest return code */
    int ssl_error;   /* sceHttpsGetSslError error out */
    int ssl_detail;  /* sceHttpsGetSslError detail out */
    int getssl_rc;   /* sceHttpsGetSslError return code */
    int status;      /* HTTP status code (0 if none) */
    int wrapper_rc;  /* probe_get() return code */
} ProbeCtx;

/* Not declared in the public psphttp.h, but exported by the sceHttp module
   (NID 0xAB1540D5). Used only for diagnostics. */
extern int sceHttpsGetSslError(int request, int *error, int *detail);

/* Parse scheme://host[:port]/path. Returns 0 on success. host receives the
   host (NUL-terminated, not resolved), port receives the explicit port (or the
   scheme default), path receives the path (always starts with '/'). */
static int probe_parse(const char *url, char *host, unsigned int hostsz,
                       unsigned short *port, const char **path)
{
    const char *p = url;
    const char *host_start;
    const char *host_end;
    const char *slash;
    unsigned int def_port;
    unsigned long v;
    unsigned int n;

    if (!strncmp(p, "https://", 8)) {
        p += 8;
        def_port = 443;
    } else if (!strncmp(p, "http://", 7)) {
        p += 7;
        def_port = 80;
    } else {
        return -1;
    }

    host_start = p;
    slash = strchr(p, '/');
    host_end = slash ? slash : (p + strlen(p));

    /* Split host and optional :port at the last ':' before the path. */
    {
        const char *colon = NULL;
        const char *q;
        for (q = host_start; q < host_end; q++) {
            if (*q == ':')
                colon = q;
        }
        if (colon) {
            v = 0;
            for (q = colon + 1; q < host_end; q++) {
                if (*q < '0' || *q > '9')
                    return -1;
                v = v * 10u + (unsigned long)(*q - '0');
                if (v > 65535ul)
                    return -1;
            }
            *port = (unsigned short)v;
            host_end = colon;
        } else {
            *port = (unsigned short)def_port;
        }
    }

    n = (unsigned int)(host_end - host_start);
    if (n == 0 || n >= hostsz)
        return -1;
    memcpy(host, host_start, n);
    host[n] = 0;

    *path = slash ? slash : "/";
    return 0;
}

/* Diagnostic GET that connects to an EXPLICIT port using
   sceHttpCreateConnection(tmpl, host, scheme, port, 0) +
   sceHttpCreateRequest(conn, method, path, 0), rather than the ...WithURL
   variants (which may ignore the port and silently use 443). Certificate and
   hostname verification are left at the SDK defaults (never disabled). */
static int probe_get(const char *url, ProbeCtx *c, int timeout_s,
                     volatile int *cancel, int *http_status)
{
    int tmpl = -1, conn = -1, req = -1;
    int status = 0;
    int rc = 0;
    int r;
    unsigned int total = 0;
    unsigned int timeout_us;
    unsigned char buf[1024];
    char host[128];
    unsigned short port = 0;
    const char *path = NULL;
    const char *scheme;

    if (http_status)
        *http_status = 0;
    if (probe_parse(url, host, sizeof host, &port, &path) != 0) {
        net_diag("probe: URL parse FAILED for %s", url);
        return -1;
    }
    scheme = !strncmp(url, "https://", 8) ? "https" : "http";

    if (timeout_s <= 0)
        timeout_s = 30;
    timeout_us = (unsigned int)timeout_s * 1000000u;

    /* Log the exact host and TCP destination port being used. */
    net_diag("probe: host=%s port=%u path=%s", host, (unsigned)port, path);

    tmpl = sceHttpCreateTemplate((char *)"PSP-Store/0.5", 1, 0);
    if (tmpl < 0) {
        net_diag("probe: sceHttpCreateTemplate FAILED r=%08x", (unsigned)tmpl);
        return -1;
    }
    sceHttpSetResolveTimeOut(tmpl, timeout_us);
    sceHttpSetResolveRetry(tmpl, 1);
    sceHttpSetConnectTimeOut(tmpl, timeout_us);
    sceHttpSetSendTimeOut(tmpl, timeout_us);
    sceHttpSetRecvTimeOut(tmpl, timeout_us);

    conn = sceHttpCreateConnection(tmpl, host, (char *)scheme, port, 0);
    if (conn < 0) {
        net_diag("probe: sceHttpCreateConnection FAILED r=%08x", (unsigned)conn);
        rc = -1;
        goto cleanup;
    }
    sceHttpSetConnectTimeOut(conn, timeout_us);
    sceHttpSetSendTimeOut(conn, timeout_us);
    sceHttpSetRecvTimeOut(conn, timeout_us);

    req = sceHttpCreateRequest(conn, PSP_HTTP_METHOD_GET, (char *)path, 0);
    if (req < 0) {
        net_diag("probe: sceHttpCreateRequest FAILED r=%08x", (unsigned)req);
        rc = -1;
        goto cleanup;
    }

    r = sceHttpSendRequest(req, NULL, 0);
    if (c)
        c->send_rc = r;
    if (r < 0) {
        int ne = 0, se = 0, sd = 0, sr = -1;
        (void)sceHttpGetNetworkErrno(req, &ne);
        sr = sceHttpsGetSslError(req, &se, &sd);
        if (c) {
            c->ssl_error = se;
            c->ssl_detail = sd;
            c->getssl_rc = sr;
        }
        net_diag("probe: send/TLS FAILED send=%08x neterrno=%d sslerror=%d "
                 "detail=%d (getsslerror r=%d)",
                 (unsigned)r, ne, se, sd, sr);
        rc = -1;
        goto cleanup;
    }

    r = sceHttpGetStatusCode(req, &status);
    if (r < 0) {
        net_diag("probe: sceHttpGetStatusCode FAILED r=%08x", (unsigned)r);
        rc = -1;
        goto cleanup;
    }
    if (c)
        c->status = status;
    if (http_status)
        *http_status = status;
    net_diag("probe: status=%d", status);

    if (status < 200 || status >= 300) {
        rc = -1;
        goto cleanup;
    }

    for (;;) {
        int n;
        if (cancel && *cancel) {
            rc = -1;
            goto cleanup;
        }
        n = sceHttpReadData(req, buf, (unsigned int)sizeof buf);
        if (n < 0) {
            rc = -1;
            goto cleanup;
        }
        if (n == 0)
            break;
        total += (unsigned int)n;
        if (c)
            c->bytes += (unsigned long)n;
    }
    net_diag("probe: body bytes=%u", total);

cleanup:
    if (req >= 0)
        sceHttpDeleteRequest(req);
    if (conn >= 0)
        sceHttpDeleteConnection(conn);
    if (tmpl >= 0)
        sceHttpDeleteTemplate(tmpl);
    return rc;
}

int https_probe_run(volatile int *cancel)
{
    int i;

    net_diag("probe: ===== HTTPS diagnostic begin (%d endpoints) =====",
             PROBE_COUNT);

    for (i = 0; i < PROBE_COUNT; i++) {
        ProbeCtx c;
        int status = 0;
        int r;

        if (cancel && *cancel) {
            net_diag("probe: cancelled before endpoint %d", i);
            break;
        }

        net_diag("probe: --- [%d] %s ---", i, g_probe_urls[i]);

        /* Explicit DNS result for this host (separate from the request). */
        network_dns_check(g_probe_urls[i]);

        c.bytes = 0;
        c.send_rc = 0;
        c.ssl_error = 0;
        c.ssl_detail = 0;
        c.getssl_rc = 0;
        c.status = 0;
        r = probe_get(g_probe_urls[i], &c, 15, cancel, &status);
        c.wrapper_rc = r;
        net_diag("probe: [%d] wrapper=%d send=%08x sslerror=%d detail=%d "
                 "getssl_rc=%d http_status=%d body_bytes=%lu",
                 i, c.wrapper_rc, (unsigned)c.send_rc, c.ssl_error,
                 c.ssl_detail, c.getssl_rc, c.status, c.bytes);
    }

    net_diag("probe: ===== HTTPS diagnostic end =====");
    return 0;
}