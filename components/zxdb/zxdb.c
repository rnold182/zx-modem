/* zxdb.c - ZXDB replies (api.zxinfo.dk v5) as the Spectrum's records.
 *
 * The JSON is walked once (jsonwalk.c); the fields the Spectrum shows are
 * caught by path and kept in small fixed tables, then written out in the
 * record layout of zxdb.h. Nothing is allocated.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "translit.h"
#include "zxdb.h"

#define API "https://api.zxinfo.dk/v5"
#define RELEASES_MAX 24

/* The 48K's machines: what runs on it. */
static const char MACHINES[] =
    "&machinetype=ZX-Spectrum%2016K&machinetype=ZX-Spectrum%2016K%2F48K"
    "&machinetype=ZX-Spectrum%2048K&machinetype=ZX-Spectrum%2048K%2F128K";

typedef struct {
    uint32_t id;
    uint16_t year;
    uint8_t avail;
    char title[ZXDB_TITLE_MAX + 1];
    char pub[ZXDB_NAME_MAX + 1];
} head_t;

int zxdb_avail(const char *t)
{
    if (!strcmp(t, "Available"))
        return ZXDB_AVAILABLE;
    if (!strncmp(t, "Distribution denied", 19))
        return ZXDB_DENIED;
    if (!strcmp(t, "MIA"))
        return ZXDB_MIA;
    if (!strcmp(t, "Never released"))
        return ZXDB_NEVER;
    return ZXDB_OTHER;
}

/* UTF-8 text into dst as ASCII, cut to max characters. */
static void set_text(char *dst, size_t max, const char *src, size_t len)
{
    char tmp[256];

    if (len > sizeof tmp - 1)
        len = sizeof tmp - 1;
    memcpy(tmp, src, len);
    len = translit_utf8((uint8_t *)tmp, len);
    if (len > max)
        len = max;
    for (size_t i = 0; i < len; i++)
        dst[i] = tmp[i] >= 32 && tmp[i] < 127 ? tmp[i] : ' ';
    dst[len] = 0;
}

/* ---- Writing records ---------------------------------------------------- */

typedef struct {
    uint8_t *p;
    size_t cap, len;
    bool full;
} out_t;

static void put(out_t *o, const void *d, size_t n)
{
    if (o->len + n > o->cap) {
        o->full = true;
        return;
    }
    memcpy(o->p + o->len, d, n);
    o->len += n;
}

static void put_u(out_t *o, uint32_t v, int bytes)
{
    uint8_t b[4];

    for (int i = 0; i < bytes; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    put(o, b, (size_t)bytes);
}

static void put_s(out_t *o, const char *s)
{
    size_t n = strlen(s);

    if (n > 255)
        n = 255;
    put_u(o, (uint32_t)n, 1);
    put(o, s, n);
}

static void put_head(out_t *o, const head_t *h)
{
    put_u(o, h->id, 3);
    put_u(o, h->year, 2);
    put_u(o, h->avail, 1);
    put_s(o, h->title);
    put_s(o, h->pub);
}

/* ---- Addresses ----------------------------------------------------------- */

size_t zxdb_search_url(char *out, size_t cap, const char *text, unsigned page)
{
    size_t k = (size_t)snprintf(out, cap, API "/search/");

    for (; *text && k + 4 < cap; text++) {
        unsigned char c = (unsigned char)*text;
        if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~')
            out[k++] = (char)c;
        else
            k += (size_t)snprintf(out + k, cap - k, "%%%02X", c);
    }
    if (k + 4 >= cap)
        return 0;
    k += (size_t)snprintf(out + k, cap - k, "?size=%d&offset=%u&mode=tiny&contenttype=SOFTWARE%s",
                          ZXDB_PAGE, page, MACHINES);
    return k < cap ? k : 0;
}

size_t zxdb_entry_url(char *out, size_t cap, uint32_t id)
{
    int k = snprintf(out, cap, API "/entries/%07u", (unsigned)id);

    return k > 0 && (size_t)k < cap ? (size_t)k : 0;
}

/* ---- Search -------------------------------------------------------------- */

typedef struct {
    uint32_t total;
    unsigned count;
    bool any;
    head_t hit[ZXDB_PAGE];
} search_t;

static void search_cb(void *ctx, const char *path, int type, const char *v, size_t len)
{
    search_t *s = ctx;
    char *rest;
    unsigned long k;
    head_t *h;

    if (type == JW_NULL)                    /* null: as if missing */
        return;

    if (!strcmp(path, "hits.total.value")) {
        s->total = (uint32_t)strtoul(v, NULL, 10);
        s->any = true;
        return;
    }
    if (strncmp(path, "hits.hits.", 10))
        return;
    k = strtoul(path + 10, &rest, 10);
    if (rest == path + 10 || k >= ZXDB_PAGE)
        return;
    if (k + 1 > s->count)
        s->count = (unsigned)k + 1;
    h = &s->hit[k];
    if (!strcmp(rest, "._id"))
        h->id = (uint32_t)strtoul(v, NULL, 10);
    else if (!strcmp(rest, "._source.title"))
        set_text(h->title, ZXDB_TITLE_MAX, v, len);
    else if (!strcmp(rest, "._source.originalYearOfRelease") && type == JW_NUMBER)
        h->year = (uint16_t)atoi(v);
    else if (!strcmp(rest, "._source.availability"))
        h->avail = (uint8_t)zxdb_avail(v);
    else if (!strcmp(rest, "._source.publishers.0.name"))
        set_text(h->pub, ZXDB_NAME_MAX, v, len);
}

size_t zxdb_search_records(const char *json, size_t n, unsigned page, uint8_t *out, size_t cap)
{
    static search_t s;
    out_t o = { out, cap, 0, false };

    memset(&s, 0, sizeof s);
    for (int i = 0; i < ZXDB_PAGE; i++)
        s.hit[i].avail = ZXDB_OTHER;
    jw_walk(json, n, search_cb, &s);        /* a cut reply: what came */
    if (!s.any)
        return 0;
    put_u(&o, s.total > 0xFFFF ? 0xFFFF : s.total, 2);
    put_u(&o, page, 1);
    put_u(&o, s.count, 1);
    for (unsigned i = 0; i < s.count; i++)
        put_head(&o, &s.hit[i]);
    return o.full ? 0 : o.len;
}

/* ---- Entry --------------------------------------------------------------- */

typedef struct {
    int release;                            /* -1: none yet */
    unsigned rel, idx;                      /* its place in the JSON */
    uint8_t format;
    uint32_t size;
    char path[ZXDB_PATH_MAX + 1];
    char comment[ZXDB_NAME_MAX + 1];
} file_t;

typedef struct {
    head_t h;
    bool any;
    char machine[ZXDB_NAME_MAX + 1];
    char genre[ZXDB_NAME_MAX + 1];
    struct {
        uint16_t year;
        char pub[ZXDB_NAME_MAX + 1];
    } rel[RELEASES_MAX];
    file_t file[ZXDB_FILES_MAX * 2];        /* every file; tapes chosen later */
    unsigned nfiles;
} entry_t;

static bool ends_with(const char *s, const char *ext)
{
    size_t n = strlen(s), e = strlen(ext);

    if (n < e)
        return false;
    for (size_t i = 0; i < e; i++)
        if (tolower((unsigned char)s[n - e + i]) != ext[i])
            return false;
    return true;
}

static void entry_cb(void *ctx, const char *path, int type, const char *v, size_t len)
{
    entry_t *e = ctx;
    char *rest;
    unsigned long r, f;

    if (type == JW_NULL)                    /* null: as if missing */
        return;

    if (!strcmp(path, "_id")) {
        e->h.id = (uint32_t)strtoul(v, NULL, 10);
        e->any = true;
        return;
    }
    if (strncmp(path, "_source.", 8))
        return;
    path += 8;
    if (!strcmp(path, "title"))
        set_text(e->h.title, ZXDB_TITLE_MAX, v, len);
    else if (!strcmp(path, "originalYearOfRelease") && type == JW_NUMBER)
        e->h.year = (uint16_t)atoi(v);
    else if (!strcmp(path, "availability"))
        e->h.avail = (uint8_t)zxdb_avail(v);
    else if (!strcmp(path, "publishers.0.name"))
        set_text(e->h.pub, ZXDB_NAME_MAX, v, len);
    else if (!strcmp(path, "machineType"))
        set_text(e->machine, ZXDB_NAME_MAX, !strncmp(v, "ZX-Spectrum ", 12) ? v + 12 : v,
                 !strncmp(v, "ZX-Spectrum ", 12) ? len - 12 : len);
    else if (!strcmp(path, "genre"))
        set_text(e->genre, ZXDB_NAME_MAX, v, len);
    else if (!strncmp(path, "releases.", 9)) {
        r = strtoul(path + 9, &rest, 10);
        if (rest == path + 9 || r >= RELEASES_MAX)
            return;
        if (!strcmp(rest, ".yearOfRelease") && type == JW_NUMBER)
            e->rel[r].year = (uint16_t)atoi(v);
        else if (!strcmp(rest, ".publishers.0.name"))
            set_text(e->rel[r].pub, ZXDB_NAME_MAX, v, len);
        else if (!strncmp(rest, ".files.", 7)) {
            char *what;
            file_t *x;
            f = strtoul(rest + 7, &what, 10);
            if (what == rest + 7)
                return;
            /* a new file: (release, index) not seen just before */
            if (!e->nfiles || e->file[e->nfiles - 1].rel != r || e->file[e->nfiles - 1].idx != f) {
                if (e->nfiles == sizeof e->file / sizeof e->file[0])
                    return;
                x = &e->file[e->nfiles++];
                memset(x, 0, sizeof *x);
                x->rel = (unsigned)r;
                x->idx = (unsigned)f;
                x->release = (int)r;
            }
            x = &e->file[e->nfiles - 1];
            if (!strcmp(what, ".path") && len <= ZXDB_PATH_MAX) {
                memcpy(x->path, v, len);
                x->path[len] = 0;
            } else if (!strcmp(what, ".size") && type == JW_NUMBER) {
                x->size = (uint32_t)strtoul(v, NULL, 10);
            } else if (!strcmp(what, ".comments") && type == JW_STRING) {
                set_text(x->comment, ZXDB_NAME_MAX, v, len);
            }
        }
    }
}

size_t zxdb_entry_record(const char *json, size_t n, uint8_t *out, size_t cap)
{
    static entry_t e;
    out_t o = { out, cap, 0, false };
    size_t at_count;
    unsigned count = 0;

    memset(&e, 0, sizeof e);
    e.h.avail = ZXDB_OTHER;
    jw_walk(json, n, entry_cb, &e);
    if (!e.any)
        return 0;
    put_head(&o, &e.h);
    put_s(&o, e.machine);
    put_s(&o, e.genre);
    at_count = o.len;
    put_u(&o, 0, 1);
    /* Tape images, then snapshots (ZXDB Loader Z5: a 48K .z80 or .sna loads
     * through the modem; a 128K one is refused when it is read). Never for
     * a title whose rights holders refused distribution (nor from ZXDB's
     * "denied" folder). */
    for (int pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < e.nfiles && e.h.avail != ZXDB_DENIED && count < ZXDB_FILES_MAX; i++) {
            file_t *x = &e.file[i];
            uint8_t fmt = pass == 0 ? (ends_with(x->path, ".tzx.zip") || ends_with(x->path, ".tzx") ? ZXDB_TZX
                                     : ends_with(x->path, ".tap.zip") || ends_with(x->path, ".tap") ? ZXDB_TAP : 0)
                                    : (ends_with(x->path, ".z80.zip") || ends_with(x->path, ".z80") ? ZXDB_Z80
                                     : ends_with(x->path, ".sna.zip") || ends_with(x->path, ".sna") ? ZXDB_SNA : 0);
            if (!fmt || !strncmp(x->path, "/denied/", 8) || x->path[0] != '/')
                continue;
            put_u(&o, fmt, 1);
            put_u(&o, x->size > 0xFFFFFF ? 0xFFFFFF : x->size, 3);
            put_u(&o, x->release < RELEASES_MAX ? e.rel[x->release].year : 0, 2);
            put_s(&o, x->release < RELEASES_MAX ? e.rel[x->release].pub : "");
            put_s(&o, x->comment);
            put_s(&o, x->path);
            count++;
        }
    if (o.full)
        return 0;
    out[at_count] = (uint8_t)count;
    return o.len;
}
