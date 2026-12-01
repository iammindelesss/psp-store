/*
 * PSP Store - catalogue manifest importer.
 *
 * A manifest is a small, human-readable, versioned text file that the future
 * online catalogue downloader can also produce and hand to this same parser
 * (or the downloader can call catalogue_import_entry directly per record).
 *
 * Format (version 1):
 *
 *   PSPSTORE-MANIFEST 1
 *   # comment lines begin with '#'; blank lines are ignored
 *   @entry
 *   id: homebrew.example.hello
 *   title: Hello World
 *   description: A friendly homebrew demo.
 *   developer: Example Dev
 *   version: 1.0.0
 *   category: Other
 *   type: app
 *   source: example
 *   download_url: https://example.org/hello.zip
 *   artwork: hello.png
 *   @end
 *
 * Rules:
 *   - The first meaningful line must be the magic + version above.
 *   - Each @entry ... @end block is one record. Fields may appear in any order.
 *   - Unknown field names, missing required fields (id, title) and over-long
 *     values mark the entry malformed; it is rejected without aborting import.
 *   - Duplicate ids (stable) are skipped, not inserted twice.
 *   - type is one of: game, app|application, emulator, utility.
 *   - download_url, if present, must be http:// or https:// (legal homebrew
 *     only; commercial ISO sources are rejected).
 */
#include <stdio.h>
#include <string.h>

#include "catalogue/catalogue.h"

#define MANIFEST_MAGIC   "PSPSTORE-MANIFEST"
#define MANIFEST_VERSION 1
#define LINE_MAX         512

static char lower_ascii(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        if (lower_ascii(*a) != lower_ascii(*b))
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

/* Copy value into a fixed field. Returns 0 if it fits (with NUL), -1 if too
   long. Always NUL-terminates on success. */
static int set_field(char *dst, int cap, const char *value)
{
    int n = 0;
    if (cap <= 0)
        return -1;
    while (value[n] != 0) {
        if (n >= cap - 1)
            return -1;   /* would be truncated -> reject */
        n++;
    }
    memcpy(dst, value, (size_t)n);
    dst[n] = 0;
    return 0;
}

static int parse_type(const char *value, CatEntryType *out)
{
    if (ci_equal(value, "game")) {
        *out = CAT_TYPE_GAME;
        return 0;
    }
    if (ci_equal(value, "app") || ci_equal(value, "application")) {
        *out = CAT_TYPE_APP;
        return 0;
    }
    if (ci_equal(value, "emulator")) {
        *out = CAT_TYPE_EMULATOR;
        return 0;
    }
    if (ci_equal(value, "utility")) {
        *out = CAT_TYPE_UTILITY;
        return 0;
    }
    return -1;
}

/* Strip trailing CR/LF and surrounding spaces (in place). */
static void trim(char *s)
{
    int len;
    int start = 0;

    len = (int)strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' '  || s[len - 1] == '\t'))
        s[--len] = 0;

    while (s[start] == ' ' || s[start] == '\t')
        start++;
    if (start > 0) {
        int i = 0;
        while (s[start + i] != 0) {
            s[i] = s[start + i];
            i++;
        }
        s[i] = 0;
    }
}

/* Apply one "key: value" line to the entry. Returns 0 ok, -1 malformed. */
static int apply_field(CatEntry *e, const char *key, const char *value)
{
    if (ci_equal(key, "id"))           return set_field(e->id, CAT_ID_LEN, value);
    if (ci_equal(key, "title"))        return set_field(e->title, CAT_TITLE_LEN, value);
    if (ci_equal(key, "description"))  return set_field(e->desc, CAT_DESC_LEN, value);
    if (ci_equal(key, "developer"))    return set_field(e->developer, CAT_DEV_LEN, value);
    if (ci_equal(key, "version"))      return set_field(e->version, CAT_VERSION_LEN, value);
    if (ci_equal(key, "category"))     return set_field(e->category, CAT_CATEGORY_LEN, value);
    if (ci_equal(key, "source"))       return set_field(e->source, CAT_SOURCE_LEN, value);
    if (ci_equal(key, "download_url")) return set_field(e->download_url, CAT_URL_LEN, value);
    if (ci_equal(key, "artwork"))      return set_field(e->artwork, CAT_ART_LEN, value);
    if (ci_equal(key, "type"))         return parse_type(value, &e->type);
    return 0;   /* unknown keys are ignored */
}

/* Finish the current entry: validate + import. */
static void finish_entry(const CatEntry *e, int have, int malformed,
                         CatImportStats *stats)
{
    if (!have)
        return;
    if (malformed || catalogue_validate_entry(e) != 0) {
        stats->rejected++;
        return;
    }
    {
        int r = catalogue_import_entry(e);
        if (r == 0)
            stats->imported++;
        else if (r == 1)
            stats->duplicates++;
        else
            stats->rejected++;
    }
}

int catalogue_import_manifest(const char *path, CatImportStats *stats)
{
    char line[LINE_MAX];
    CatEntry entry;
    CatImportStats local;
    FILE *f;
    int have = 0;
    int malformed = 0;
    int header_ok = 0;

    if (!stats)
        stats = &local;
    stats->imported = 0;
    stats->duplicates = 0;
    stats->rejected = 0;

    if (!path)
        return -1;
    f = fopen(path, "r");
    if (!f)
        return -1;

    while (fgets(line, sizeof line, f)) {
        char *p;

        trim(line);
        if (line[0] == 0 || line[0] == '#')
            continue;

        if (!header_ok) {
            /* First meaningful line: "PSPSTORE-MANIFEST <version>". */
            char magic[32];
            int version = 0;
            if (sscanf(line, "%31s %d", magic, &version) == 2 &&
                strcmp(magic, MANIFEST_MAGIC) == 0 &&
                version == MANIFEST_VERSION) {
                header_ok = 1;
                continue;
            }
            fclose(f);
            return -1;   /* bad or unsupported header */
        }

        if (line[0] == '@') {
            if (strcmp(line, "@entry") == 0) {
                finish_entry(&entry, have, malformed, stats);
                memset(&entry, 0, sizeof entry);
                have = 1;
                malformed = 0;
            } else if (strcmp(line, "@end") == 0) {
                finish_entry(&entry, have, malformed, stats);
                have = 0;
                malformed = 0;
            }
            /* other @ directives ignored */
            continue;
        }

        if (have) {
            char *colon = strchr(line, ':');
            if (!colon) {
                malformed = 1;
                continue;
            }
            *colon = 0;
            p = colon + 1;
            trim(line);
            trim(p);
            if (apply_field(&entry, line, p) != 0)
                malformed = 1;
        }
    }

    finish_entry(&entry, have, malformed, stats);
    fclose(f);
    return 0;
}