/*
 * zxdb.h - ZXDB (api.zxinfo.dk v5) replies as short records for the
 * Spectrum: the modem's zxdb service (0x06, docs/link-protocol.md 6.6).
 *
 * Plain C99, shared by the firmware and the host tests. The API's JSON is
 * big (17 KB for ten search results, 5-30 KB for an entry), so it is never
 * parsed into a tree: jw_walk reports every value with its path, and the
 * builders keep only the fields the Spectrum shows. All text comes out as
 * 7-bit ASCII (translit).
 *
 * Search record list:   [total:2][page:1][count:1] then per entry
 *   [id:3][year:2][avail:1][tlen:1][title][plen:1][publisher]
 * Entry:                [id:3][year:2][avail:1][tlen:1][title][plen:1][publisher]
 *   [mlen:1][machine][glen:1][genre][files:1] then per file (tapes first,
 *   then snapshots: format 1 tap, 2 tzx, 3 z80, 4 sna)
 *   [format:1][size:3][year:2][plen:1][publisher][clen:1][comment][pathlen:1][path]
 * avail: ZXDB_* below. year 0 = unknown. A denied entry lists no files.
 */
#ifndef ZXDB_H
#define ZXDB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ZXDB_AVAILABLE = 0,     /* "Available" */
    ZXDB_DENIED = 1,        /* "Distribution denied..." : never offered for loading */
    ZXDB_MIA = 2,           /* "MIA": no copy known */
    ZXDB_NEVER = 3,         /* "Never released" */
    ZXDB_OTHER = 4,         /* anything else */
};

enum { ZXDB_TAP = 1, ZXDB_TZX = 2, ZXDB_Z80 = 3, ZXDB_SNA = 4 };

#define ZXDB_PAGE      10   /* results per search page */
#define ZXDB_TITLE_MAX 40
#define ZXDB_NAME_MAX  30
#define ZXDB_PATH_MAX  160
#define ZXDB_FILES_MAX 12

/* ---- JSON walker ------------------------------------------------------- */

enum { JW_STRING, JW_NUMBER, JW_TRUE, JW_FALSE, JW_NULL };

/* path: keys and array indices joined with '.', e.g. "hits.hits.3._id".
 * val: a string's text (escapes decoded, UTF-8 kept, cut at 255 bytes) or
 * a number's digits. */
typedef void (*jw_cb)(void *ctx, const char *path, int type, const char *val, size_t len);

/* Walks the whole document. 0 = well formed, -1 = broken or cut short
 * (everything before the break has been reported). */
int jw_walk(const char *json, size_t n, jw_cb cb, void *ctx);

/* ---- ZXDB ---------------------------------------------------------------- */

/* The search address for text (URL-encoded here) and page (0 = first):
 * software for a 16K/48K machine. Returns its length, 0 if it doesn't fit. */
size_t zxdb_search_url(char *out, size_t cap, const char *text, unsigned page);

/* The entry address for id. */
size_t zxdb_entry_url(char *out, size_t cap, uint32_t id);

/* Records from a search reply / an entry reply. Return the record length, or
 * 0 if the JSON wasn't a reply of that kind. */
size_t zxdb_search_records(const char *json, size_t n, unsigned page, uint8_t *out, size_t cap);
size_t zxdb_entry_record(const char *json, size_t n, uint8_t *out, size_t cap);

/* ZXDB_* for an availability text. */
int zxdb_avail(const char *text);

#ifdef __cplusplus
}
#endif

#endif
