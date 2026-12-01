# PSP Store — Catalogue (Milestone 3)

This document describes the catalogue data layer: its memory/pagination design,
the on-disk cache format, the import manifest format, and how the future
networking milestone will reuse the import API.

## Memory and pagination design

The catalogue is **disk-backed and paged**. There is no fixed ceiling on the
number of entries (the old `CAT_MAX_ENTRIES 512` limit is gone); the dataset is
bounded only by the Memory Stick.

* **Canonical store:** a single file, `catalogue.cst`, on the Memory Stick
  (next to the EBOOT). It holds a header plus a fixed-size record per entry.
* **In-RAM page cache:** `CAT_PAGE_SIZE` (32) entries, about 21 KB
  (`32 × 664` bytes). `catalogue_get(index)` loads the page containing `index`
  on demand and returns a pointer into that page.
* **Predictable RAM:** the only large buffers are the page cache, a fixed
  result-index buffer (`UI_MAX_RESULTS` = 1024 ints ≈ 4 KB in the UI), and the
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

* Each `@entry` … `@end` block is one record; fields may appear in any order.
* Required: `id` and `title`. `type` is one of `game`, `app`/`application`,
  `emulator`, `utility`.
* Unknown field names are ignored. A missing required field, an unknown type, or
  a value that does not fit its field marks the entry malformed; it is rejected
  without aborting the import.
* Duplicate ids (stable) are skipped, not inserted twice.
* `download_url`, if present, must be `http://` or `https://`. This keeps the
  catalogue to legal homebrew and rejects commercial ISO sources.

Import is user-facing via **Settings → Import catalogue**, which reads
`catalogue.manifest` from the application directory and reports
`Imported N, D dup, B bad` in the status line. No records are ever invented;
with no manifest the catalogue stays empty.

## Reuse by the future networking milestone

The import path is UI-independent and reusable:

* `catalogue_import_entry(const CatEntry *)` — validate + stable-id dedupe +
  insert one record (returns 0 ok, 1 duplicate, -1 invalid).
* `catalogue_import_manifest(path, &stats)` — parse a manifest file.

When networking is added, the downloader can either write the fetched manifest
to a file and call `catalogue_import_manifest`, or parse the remote metadata and
call `catalogue_import_entry` per record. No networking is implemented in this
milestone.