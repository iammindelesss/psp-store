/*
 * PSP Store - minimal HTTP(S) GET client.
 *
 * Built directly on the PSPSDK HTTP library (sceHttp*). Supports both http://
 * and https:// URLs; for https the SDK's default certificate store is used
 * (sceHttpsLoadDefaultCert is called during network_init) and certificate
 * verification is never disabled.
 *
 * The response body is streamed to a caller callback in bounded chunks, so a
 * large catalogue is never held in RAM. Redirects are enabled, connect/send/
 * receive/resolve timeouts are applied, and the request can be cancelled
 * through a flag. All handles are released on every exit path.
 */
#ifndef PSPSTORE_HTTP_H
#define PSPSTORE_HTTP_H

/* Invoked for each chunk of the response body. Return 0 to continue, or a
   non-zero value to abort the transfer (the request is then cancelled). */
typedef int (*HttpChunkFn)(const unsigned char *data, int len, void *ctx);

/* Invoked as the body is received. downloaded is the cumulative body byte
   count; total is the Content-Length when the server provided a reliable one,
   or 0 when it is unknown (the UI then shows an indeterminate indicator).
   ctx is the caller's opaque pointer. */
typedef void (*HttpProgressFn)(unsigned int downloaded, unsigned int total,
                               void *ctx);

/* Perform an HTTP/HTTPS GET.
   url         : absolute http:// or https:// URL (must not be NULL/empty)
   cb          : chunk callback (may be NULL to discard the body)
   ctx         : opaque pointer passed back to cb
   timeout_s   : per-operation timeout in seconds (<=0 uses a 30s default)
   cancel      : pointer to a cancel flag; a non-zero value aborts (may be NULL)
   http_status : receives the HTTP status code on return (may be NULL)
   prog        : optional byte-progress callback (may be NULL)
   prog_ctx    : opaque pointer passed back to prog

   Returns 0 on success (2xx), or a negative value whose magnitude is a
   NET_ERR_* code (NET_ERR_HTTP, NET_ERR_BAD_RESPONSE, NET_ERR_CANCELLED,
   NET_ERR_TOO_LARGE). */
int http_get(const char *url, HttpChunkFn cb, void *ctx, int timeout_s,
             volatile int *cancel, int *http_status,
             HttpProgressFn prog, void *prog_ctx);

#endif /* PSPSTORE_HTTP_H */