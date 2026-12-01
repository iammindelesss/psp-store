# PSP Store - Catalogue and Networking (Milestone 4)

This document describes the catalogue data layer (memory/pagination design, the
on-disk cache format, the import manifest format) and the Milestone 4 networking
subsystem that retrieves the real online homebrew catalogue and feeds it into
the same import API.

## Memory and pagination design

The catalogue is **disk-backed and paged**. There is no fixed ceiling on the
number of entries (the old `CAT_MAX_ENTRIES 512` limit is gone); the dataset is
bounded only by the Memory Stick.

* **Canonical store:** a single file, `catalogue.cst`, on the Memory Stick
  (next to the EBOOT). It holds a header plus a fixed-size record per entry.
* **In-RAM page cache:** `CAT_PAGE_SIZE` (32) entries, about 21 KB
  (`32 x 664` bytes). `catalogue_get(index)` loads the page containing `index`
  on demand and returns a pointer into that page.
* **Predictable RAM:** the only large buffers are the page cache, a fixed
  result-index buffer (`UI_MAX_RESULTS` = 1024 ints = 4 KB in the UI), and the
  on-screen-keyboard text buffer. Total well under 40 KB.
* **Browsing:** the Library iterates by global index, so D-pad Up/Down scroll
  forward and backward through the entire store, paging records in as needed.
  Only the ~8 visible rows are materialised at a time (callback-based list).
* **Search / filter / sort** iterate the store by index and fill a caller
  index array (bounded by `max`), so they work unchanged with paging.
* **Allocation failures:** the store uses no heap allocation; a failed file
  operation returns an error and leaves the in-RAM page zeroed for that slot.

## On-disk cache format (version 2)

All integers are little-endian and written field-by-field, so the format never
depends on compiler padding or host endianness.

```
Header (20 bytes)
  magic[8]   = "PSPCAT2\0"
  u32 version = 2
  u32 count   = number of records
  u32 record  = 664 (CAT_RECORD_SIZE)

Record (664 bytes), record i at offset 20 + i*664
  char id[40]
  char title[48]
  char description[200]
  char developer[40]
  char version[16]
  char category[32]
  char source[24]
  char download_url[128]
  char artwork[128]
  u32  size
  u8   type        (0 game, 1 app, 2 emulator, 3 utility)
  u8   flags       (bit0 installed, bit1 favourite)
  u16  reserved
```

Loading is defensive: a missing file is an empty catalogue; a bad magic,
unsupported version, wrong record size, or truncated file is rejected and the
file is left untouched. Writes are flushed immediately (mutations write
through); removals rewrite to a temp file and atomically rename, so an existing
valid cache is preserved if a save fails. `catalogue_save` only flushes, so
there are no redundant writes when nothing changed.

## Import manifest format (version 1)

A manifest is a small, human-readable text file. The first meaningful line must
be the magic and version; blank lines and lines beginning with `#` are ignored.

```
PSPSTORE-MANIFEST 1
# comment
@entry
id: homebrew.example.hello
title: Hello World
description: A friendly homebrew demo.
developer: Example Dev
version: 1.0.0
category: Other
type: app
source: example
download_url: https://example.org/hello.zip
artwork: hello.png
@end
```

Rules:

* Each `@entry` ... `@end` block is one record; fields may appear in any order.
* Required: `id` and `title`. `type` is one of `game`, `app`/`application`,
  `emulator`, `utility`.
* Unknown field names are ignored. A missing required field, an unknown type, or
  a value that does not fit its field marks the entry malformed; it is rejected
  without aborting the import.
* Duplicate ids (stable) are skipped, not inserted twice.
* `download_url`, if present, must be `http://` or `https://`. This keeps the
  catalogue to legal homebrew and rejects commercial ISO sources.

Import is user-facing via **Settings -> Import catalogue**, which reads
`catalogue.manifest` from the application directory and reports
`Imported N, D dup, B bad` in the status line. No records are ever invented;
with no manifest the catalogue stays empty.

## Networking subsystem (Milestone 4)

The networking code lives in `src/network/` and is UI-independent:

* `network.c/.h` - module loading, stack init/shutdown, WLAN switch detection,
  connect via the first saved Wi-Fi profile, a single reusable worker thread and
  the shared `g_net` status snapshot.
* `http.c/.h` - a bounded, cancellable HTTP(S) GET built on `sceHttp*`.
* `catalogue_sync.c/.h` - incremental PKGi CSV parser that imports records
  through `catalogue_import_entry`.

### Verified PSPSDK APIs

All entry points were checked against the SDK headers before use:

* Modules: `sceUtilityLoadModule` / `sceUtilityUnloadModule`
  (`psputility_modules.h`, `PSP_MODULE_NET_COMMON/INET/PARSEURI/PARSEHTTP/HTTP/SSL`).
* Core: `sceNetInit` / `sceNetTerm` (`pspnet.h`),
  `sceNetInetInit` / `sceNetInetTerm` (`pspnet_inet.h`).
* Access point: `sceNetApctlInit` / `sceNetApctlTerm` / `sceNetApctlConnect` /
  `sceNetApctlDisconnect` / `sceNetApctlGetState` (`pspnet_apctl.h`).
* DNS: `sceNetResolverInit` / `sceNetResolverTerm` (`pspnet_resolver.h`).
* HTTP: `sceHttpInit` / `sceHttpEnd` / `sceHttpCreateTemplate` /
  `sceHttpCreateConnectionWithURL` / `sceHttpCreateRequestWithURL` /
  `sceHttpSetConnectTimeOut` / `sceHttpSetSendTimeOut` / `sceHttpSetRecvTimeOut`
  / `sceHttpSetResolveTimeOut` / `sceHttpSetResolveRetry` /
  `sceHttpEnableRedirect` / `sceHttpSendRequest` / `sceHttpGetStatusCode` /
  `sceHttpReadData` / `sceHttpDeleteRequest` / `sceHttpDeleteConnection` /
  `sceHttpDeleteTemplate` (`psphttp.h`).
* TLS: `sceSslInit` / `sceSslEnd` (`pspssl.h`), `sceHttpsInit` / `sceHttpsEnd` /
  `sceHttpsLoadDefaultCert` (`psphttp.h`). Certificate verification is left at
  the SDK default and is never disabled.
* WLAN: `sceWlanGetSwitchState` (`pspwlan.h`).
* Clock: `sceRtcGetCurrentClock` / `sceRtcGetTime_t` (`psprtc.h`).

### Catalogue source

The online source is the maintained PSP homebrew database published by the
pspdev project:

* Repository: `https://github.com/pspdev/homebrew` (Unlicense).
* Machine-readable catalogue: `https://pspdev.github.io/homebrew/pkgi.txt`.

`pkgi.txt` is the PKGi CSV text format, one record per line:

```
contentid,type,name,description,rap,url,size,checksum
```

`type` is one of: 0 unknown, 1 game, 2 dlc, 3 theme, 4 psx, 5 demo, 6 update,
7 emulator, 8 application. For the homebrew database `contentid` is empty, so a
stable id is derived from the download URL (FNV-1a, `hb%08x`). Only records with
an `http(s)` download URL are accepted; nothing commercial is included.

### Refresh behaviour and offline-first guarantees

The refresh is **two-phase and atomic** so an interrupted download can never
commit an incomplete catalogue:

1. **Download (worker thread):** the response is streamed to a temporary file
   (`catalogue.refresh`) in bounded 1 KiB chunks; the full body is never held in
   RAM. Any transport error, non-2xx status, timeout or cancellation deletes the
   temporary file and leaves the existing catalogue untouched.
2. **Import (UI thread):** only after a complete download are records read from
   the temporary file in bounded batches (16 per frame) and fed through the
   existing `catalogue_import_entry` (validate + stable-id dedupe + PSPCAT2
   persistence). The temporary file is then removed.

No second permanent database is created; memory stays bounded for large
catalogues. The source URL and last-refresh time are persisted in `net.cfg`
next to the EBOOT. The application launches and browses/searches fully offline;
a failed refresh never prevents start-up or corrupts cached data.

### UI

Settings shows a live network panel (state, error, source, last refresh, and
added/duplicate/rejected counts) plus actions: Connect to Wi-Fi, Disconnect,
Refresh Catalogue, Import catalogue, About, Themes. The Library header shows
whether the entries are cached or freshly refreshed. The control scheme is
unchanged: D-pad navigates, L/R switch tabs, Cross activates, Circle goes back,
Start returns to the Library. D-pad Left/Right never switch tabs.

### Limitations

* TLS reachability from real PSP hardware (the device's default certificate
  store and the server's TLS version) cannot be verified without a device; CI
  only proves compilation and packaging.
* The worker thread never touches the catalogue or `g_net`. It publishes
  progress/results through a seqlock-protected message; the UI thread is the sole
  owner of `g_net` and the catalogue (it applies messages and pumps the import),
  so the UI never reads partially updated state. Shutdown cancels the worker and
  waits for it to exit gracefully before tearing the stack down.