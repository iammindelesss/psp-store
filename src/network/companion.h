/*
 * PSP Store - PC companion client.
 *
 * When "Use PC Companion" is enabled, PSP Store talks to the companion
 * running on the user's Windows PC over plain local HTTP instead of
 * connecting directly to the internet over HTTPS. This works around the
 * PSP's sceHttp TLS stack, which cannot complete handshakes with modern
 * (TLS 1.2/1.3) websites.
 *
 * The companion is the only component that speaks to the public internet
 * (verified HTTPS to pspdev.github.io). PSP Store talks to the companion
 * over local HTTP, which the PSP's existing sceHttp client handles fine.
 *
 * All functions here are UI-thread safe. Network I/O (discovery/status)
 * must be done through the worker thread, like catalogue_sync_download.
 *
 * Configuration (companion IP + enabled flag) is persisted in net.cfg
 * next to the EBOOT.
 */
#ifndef PSPSTORE_COMPANION_H
#define PSPSTORE_COMPANION_H

#include "network/network.h"

/* Companion listen port (matches the PC service default). */
#define COMPANION_PORT 8081

/* Initialise: load companion config from net.cfg. Safe to call at start-up. */
void companion_init(void);

/* Save companion config to net.cfg. Called at shutdown. */
void companion_shutdown(void);

/* Get the configured companion IP address (may be empty). */
void companion_get_ip(char *buf, int bufsz);

/* Set the companion IP address. Validates the IPv4 address before storing;
   an invalid address clears the saved IP. Persisted immediately to net.cfg. */
void companion_set_ip(const char *ip);

/* Validate a dotted-decimal IPv4 address. Returns 1 if valid, 0 otherwise. */
int companion_validate_ip(const char *ip);

/* Is the companion enabled? */
int companion_is_enabled(void);

/* Enable or disable the companion. */
void companion_set_enabled(int enabled);

/* Build the catalogue source URL for the current mode:
 *   companion enabled:  http://<ip>:8081/api/catalogue
 *   companion disabled: https://pspdev.github.io/homebrew/pkgi.txt (direct)
 * Returns 0 on success, -1 if companion is enabled but no IP is set. */
int companion_source_url(char *buf, int bufsz);

/* Build a download URL for a catalogue entry id:
 *   http://<ip>:8081/api/download?id=<id>
 * Returns 0 on success, -1 if companion is not enabled or no IP. */
int companion_download_url(const char *entry_id, char *buf, int bufsz);

/* Discover the companion (GET /api/discovery). Calls http_get on the
 * worker thread context; returns 0 on success, negative NET_ERR_* on failure.
 * out must point to a caller-provided buffer of outsz bytes. */
int companion_discover(char *out, int outsz);

/* Check companion status (GET /api/status). Same conventions as discover. */
int companion_status(char *out, int outsz);

#endif /* PSPSTORE_COMPANION_H */
