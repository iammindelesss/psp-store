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

#include "network/network.h"
#include "network/http.h"
#include "network/https_probe.h"

/* Candidate endpoints (all legitimate, publicly trusted):
 *   0: production baseline (GitHub Pages; modern TLS, ISRG Root X1)
 *   1: IANA example host (modern TLS, public root)
 *   2: DigiCert (DigiCert Global Root; modern TLS)
 *   3: badssl TLS-1.0 endpoint (explicitly accepts TLS 1.0)
 *   4: badssl TLS-1.1 endpoint (explicitly accepts TLS 1.1)
 *   5: badssl TLS-1.2 endpoint (explicitly accepts TLS 1.2)
 *   6: badssl untrusted-root endpoint (exercises certificate-chain rejection)
 * The badssl endpoints are a well-known public TLS diagnostic service. The
 * version-specific endpoints map the PSP's exact TLS-version ceiling.
 */
static const char *const g_probe_urls[] = {
    "https://pspdev.github.io/homebrew/pkgi.txt",
    "https://example.com/",
    "https://www.digicert.com/",
    "https://tls-v1-0.badssl.com/",
    "https://tls-v1-1.badssl.com/",
    "https://tls-v1-2.badssl.com/",
    "https://untrusted-root.badssl.com/",
};
#define PROBE_COUNT ((int)(sizeof(g_probe_urls) / sizeof(g_probe_urls[0])))

typedef struct {
    unsigned long bytes;
} ProbeCtx;

static int probe_write(const unsigned char *data, int len, void *vctx)
{
    ProbeCtx *c = (ProbeCtx *)vctx;
    (void)data;
    c->bytes += (unsigned long)len;
    return 0;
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
        r = http_get(g_probe_urls[i], probe_write, &c, 15, cancel, &status,
                     NULL, NULL);
        net_diag("probe: [%d] result r=%d http_status=%d body_bytes=%lu",
                 i, r, status, c.bytes);
    }

    net_diag("probe: ===== HTTPS diagnostic end =====");
    return 0;
}