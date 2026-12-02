/*
 * PSP Store - minimal HTTP(S) GET client (PSPSDK sceHttp*).
 *
 * Verified entry points (psphttp.h):
 *   sceHttpCreateTemplate / sceHttpDeleteTemplate
 *   sceHttpCreateConnectionWithURL / sceHttpDeleteConnection
 *   sceHttpCreateRequestWithURL   / sceHttpDeleteRequest
 *   sceHttpSetConnectTimeOut / sceHttpSetSendTimeOut / sceHttpSetRecvTimeOut
 *   sceHttpSetResolveTimeOut / sceHttpSetResolveRetry
 *   sceHttpEnableRedirect
 *   sceHttpSendRequest / sceHttpGetStatusCode / sceHttpReadData
 */
#include <string.h>

#include <psphttp.h>

#include "network/network.h"
#include "network/http.h"

/* Not declared in the public psphttp.h, but exported by the sceHttp module
   (NID 0xAB1540D5) and linked from libpsphttp.a (sceHttp_0051.o). Signature
   per the SDK import stub / community headers. Used only for diagnostics. */
extern int sceHttpsGetSslError(int request, int *error, int *detail);

/* Hard upper bound on a single response body (8 MiB). The catalogue is far
   smaller than this; the cap keeps memory and time bounded even against a
   misbehaving server. */
#define HTTP_MAX_BYTES   (8u * 1024u * 1024u)
#define HTTP_CHUNK       1024
#define HTTP_DEFAULT_TIMEOUT 30

int http_get(const char *url, HttpChunkFn cb, void *ctx, int timeout_s,
             volatile int *cancel, int *http_status,
             HttpProgressFn prog, void *prog_ctx)
{
    int tmpl = -1, conn = -1, req = -1;
    int status = 0;
    int rc = 0;
    int r;
    unsigned int total = 0;
    unsigned int content_len = 0;
    unsigned int timeout_us;
    unsigned char buf[HTTP_CHUNK];

    if (http_status)
        *http_status = 0;
    if (!url || url[0] == 0)
        return -NET_ERR_HTTP;

    if (timeout_s <= 0)
        timeout_s = HTTP_DEFAULT_TIMEOUT;
    timeout_us = (unsigned int)timeout_s * 1000000u;

    net_diag("http: GET %s", url);

    tmpl = sceHttpCreateTemplate((char *)"PSP-Store/0.5", 1, 0);
    if (tmpl < 0) {
        net_diag("http: sceHttpCreateTemplate FAILED r=%08x", (unsigned)tmpl);
        return -NET_ERR_HTTP;
    }

    /* Apply timeouts at the template level so they cover DNS + connect. */
    sceHttpSetResolveTimeOut(tmpl, timeout_us);
    sceHttpSetResolveRetry(tmpl, 1);
    sceHttpSetConnectTimeOut(tmpl, timeout_us);
    sceHttpSetSendTimeOut(tmpl, timeout_us);
    sceHttpSetRecvTimeOut(tmpl, timeout_us);

    /* Follow redirects (e.g. http -> https, or moved resources). */
    sceHttpEnableRedirect(tmpl);

    conn = sceHttpCreateConnectionWithURL(tmpl, url, 0);
    if (conn < 0) {
        net_diag("http: connect/DNS FAILED r=%08x", (unsigned)conn);
        rc = -NET_ERR_HTTP;
        goto cleanup;
    }
    sceHttpSetConnectTimeOut(conn, timeout_us);
    sceHttpSetSendTimeOut(conn, timeout_us);
    sceHttpSetRecvTimeOut(conn, timeout_us);

    req = sceHttpCreateRequestWithURL(conn, PSP_HTTP_METHOD_GET,
                                      (char *)url, 0);
    if (req < 0) {
        net_diag("http: sceHttpCreateRequestWithURL FAILED r=%08x",
                 (unsigned)req);
        rc = -NET_ERR_HTTP;
        goto cleanup;
    }

    r = sceHttpSendRequest(req, NULL, 0);
    if (r < 0) {
        int ne = 0, se = 0, sd = 0, sr = -1;
        (void)sceHttpGetNetworkErrno(req, &ne);
        sr = sceHttpsGetSslError(req, &se, &sd);
        net_diag("http: send/TLS FAILED r=%08x neterrno=%d sslerror=%d "
                 "detail=%d (getsslerror r=%d)",
                 (unsigned)r, ne, se, sd, sr);
        rc = -NET_ERR_HTTP;
        goto cleanup;
    }

    r = sceHttpGetStatusCode(req, &status);
    if (r < 0) {
        net_diag("http: sceHttpGetStatusCode FAILED r=%08x", (unsigned)r);
        rc = -NET_ERR_HTTP;
        goto cleanup;
    }
    if (http_status)
        *http_status = status;
    net_diag("http: status=%d", status);

    /* Only a 2xx body is consumed; anything else preserves the catalogue. */
    if (status < 200 || status >= 300) {
        rc = -NET_ERR_BAD_RESPONSE;
        goto cleanup;
    }

    /* Read Content-Length when the server supplies a reliable value. A missing
       or unknown length (SceULong64 -1 / 0) leaves content_len 0, in which case
       the UI shows an indeterminate indicator plus the byte count. */
    {
        SceULong64 cl = 0;
        if (sceHttpGetContentLength(req, &cl) == 0 && cl > 0 &&
            cl <= (SceULong64)HTTP_MAX_BYTES)
            content_len = (unsigned int)cl;
    }
    net_diag("http: content-length=%u", content_len);
    if (prog)
        prog(0, content_len, prog_ctx);

    for (;;) {
        int n;

        if (cancel && *cancel) {
            rc = -NET_ERR_CANCELLED;
            goto cleanup;
        }

        n = sceHttpReadData(req, buf, (unsigned int)sizeof buf);
        if (n < 0) {
            rc = -NET_ERR_HTTP;
            goto cleanup;
        }
        if (n == 0)
            break;   /* end of body */

        total += (unsigned int)n;
        if (total > HTTP_MAX_BYTES) {
            rc = -NET_ERR_TOO_LARGE;
            goto cleanup;
        }

        if (cb) {
            if (cb(buf, n, ctx) != 0) {
                rc = -NET_ERR_CANCELLED;
                goto cleanup;
            }
        }

        if (prog)
            prog(total, content_len, prog_ctx);
    }
    net_diag("http: body bytes=%u", total);

cleanup:
    if (req >= 0)
        sceHttpDeleteRequest(req);
    if (conn >= 0)
        sceHttpDeleteConnection(conn);
    if (tmpl >= 0)
        sceHttpDeleteTemplate(tmpl);
    return rc;
}