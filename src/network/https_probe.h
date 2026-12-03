/*
 * PSP Store - TEMPORARY HTTPS diagnostic probe.
 *
 * This is NOT part of the production catalogue refresh. It runs a small,
 * fixed set of HTTPS GETs against known public endpoints with different TLS
 * and certificate configurations, and records for each: hostname, DNS result,
 * HTTPS send result, sceHttpsGetSslError return + error/detail values, and
 * HTTP status (if the handshake succeeds). All output goes to net.log.
 *
 * It exists only to gather real-hardware data so the TLS failure can be
 * attributed (protocol version vs cipher vs certificate chain vs hostname).
 * Remove this module and its Settings entry once the data is collected.
 */
#ifndef PSPSTORE_HTTPS_PROBE_H
#define PSPSTORE_HTTPS_PROBE_H

/* Run the probe against the built-in endpoint list. Must be called on the
   worker thread (after the HTTP/SSL stack is up). cancel may be NULL. */
int https_probe_run(volatile int *cancel);

#endif /* PSPSTORE_HTTPS_PROBE_H */