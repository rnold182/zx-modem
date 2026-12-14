/* jsonwalk.c - a JSON reader that reports values by path, keeping no tree.
 *
 * Recursive descent over the text; the path of the value being read is a
 * string that grows and shrinks with the nesting (at most 16 levels, 200
 * characters: deeper or longer parts are walked but not reported).
 */
#include <stdio.h>
#include <string.h>
#include "zxdb.h"

#define PATH_MAX_LEN 200
#define VAL_MAX      256
#define DEPTH_MAX    16

typedef struct {
    const char *s;
    size_t n, i;
    jw_cb cb;
    void *ctx;
    char path[PATH_MAX_LEN + 24];
    size_t plen;
    int depth;
    char val[VAL_MAX];
} jw_t;

static void ws(jw_t *w)
{
    while (w->i < w->n && (w->s[w->i] == ' ' || w->s[w->i] == '\n' || w->s[w->i] == '\r' ||
                           w->s[w->i] == '\t'))
        w->i++;
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* A string at w->i (on its quote) into w->val; returns its length or -1. */
static int string(jw_t *w)
{
    size_t k = 0;

    if (w->i >= w->n || w->s[w->i] != '"')
        return -1;
    w->i++;
    while (w->i < w->n) {
        char c = w->s[w->i++];
        unsigned u;

        if (c == '"') {
            w->val[k < VAL_MAX ? k : VAL_MAX - 1] = 0;
            return (int)(k < VAL_MAX - 1 ? k : VAL_MAX - 1);
        }
        if (c == '\\') {
            if (w->i >= w->n)
                return -1;
            c = w->s[w->i++];
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': case 'f': c = ' '; break;
            case 'u':                       /* \uXXXX: as UTF-8 (BMP only) */
                if (w->i + 4 > w->n)
                    return -1;
                u = 0;
                for (int j = 0; j < 4; j++) {
                    int h = hex(w->s[w->i++]);
                    if (h < 0)
                        return -1;
                    u = u << 4 | (unsigned)h;
                }
                if (u < 0x80) {
                    c = (char)u;
                } else {
                    char b[3];
                    int nb = 0;
                    if (u < 0x800) {
                        b[nb++] = (char)(0xC0 | u >> 6);
                    } else {
                        b[nb++] = (char)(0xE0 | u >> 12);
                        b[nb++] = (char)(0x80 | ((u >> 6) & 0x3F));
                    }
                    b[nb++] = (char)(0x80 | (u & 0x3F));
                    for (int j = 0; j < nb; j++)
                        if (k < VAL_MAX - 1)
                            w->val[k++] = b[j];
                    continue;
                }
                break;
            default: break;                 /* \" \\ \/ */
            }
        }
        if (k < VAL_MAX - 1)
            w->val[k++] = c;
    }
    return -1;
}

static void report(jw_t *w, int type, const char *v, size_t len)
{
    if (w->plen <= PATH_MAX_LEN)
        w->cb(w->ctx, w->path, type, v, len);
}

static int value(jw_t *w);

/* Adds ".part" to the path (the first part without the dot); returns the
 * old length to restore. */
static size_t push(jw_t *w, const char *part, size_t len)
{
    size_t old = w->plen;

    if (w->plen + 1 + len <= PATH_MAX_LEN) {
        if (w->plen)
            w->path[w->plen++] = '.';
        memcpy(w->path + w->plen, part, len);
        w->plen += len;
    } else {
        w->plen = PATH_MAX_LEN + 1;         /* too long: not reported */
    }
    w->path[w->plen <= PATH_MAX_LEN ? w->plen : PATH_MAX_LEN] = 0;
    return old;
}

static void pop(jw_t *w, size_t old)
{
    w->plen = old;
    w->path[old] = 0;
}

static int object(jw_t *w)
{
    w->i++;                                 /* { */
    ws(w);
    if (w->i < w->n && w->s[w->i] == '}') {
        w->i++;
        return 0;
    }
    for (;;) {
        int len;
        size_t old;
        char key[64];

        ws(w);
        len = string(w);
        if (len < 0)
            return -1;
        if (len > (int)sizeof key - 1)      /* (keys in ZXDB are short) */
            len = (int)sizeof key - 1;
        memcpy(key, w->val, (size_t)len);
        key[len] = 0;
        ws(w);
        if (w->i >= w->n || w->s[w->i] != ':')
            return -1;
        w->i++;
        old = push(w, key, strlen(key));
        if (value(w) < 0)
            return -1;
        pop(w, old);
        ws(w);
        if (w->i >= w->n)
            return -1;
        if (w->s[w->i] == ',') {
            w->i++;
            continue;
        }
        if (w->s[w->i] == '}') {
            w->i++;
            return 0;
        }
        return -1;
    }
}

static int array(jw_t *w)
{
    unsigned idx = 0;

    w->i++;                                 /* [ */
    ws(w);
    if (w->i < w->n && w->s[w->i] == ']') {
        w->i++;
        return 0;
    }
    for (;;) {
        char num[12];
        size_t old;

        snprintf(num, sizeof num, "%u", idx++);
        old = push(w, num, strlen(num));
        if (value(w) < 0)
            return -1;
        pop(w, old);
        ws(w);
        if (w->i >= w->n)
            return -1;
        if (w->s[w->i] == ',') {
            w->i++;
            continue;
        }
        if (w->s[w->i] == ']') {
            w->i++;
            return 0;
        }
        return -1;
    }
}

static int value(jw_t *w)
{
    int r;

    ws(w);
    if (w->i >= w->n)
        return -1;
    switch (w->s[w->i]) {
    case '{':
    case '[':
        if (++w->depth > DEPTH_MAX)
            return -1;
        r = w->s[w->i] == '{' ? object(w) : array(w);
        w->depth--;
        return r;
    case '"':
        r = string(w);
        if (r < 0)
            return -1;
        report(w, JW_STRING, w->val, (size_t)r);
        return 0;
    case 't':
    case 'f':
    case 'n': {
        static const char *words[] = { "true", "false", "null" };
        static const int types[] = { JW_TRUE, JW_FALSE, JW_NULL };
        for (int k = 0; k < 3; k++) {
            size_t l = strlen(words[k]);
            if (w->i + l <= w->n && !memcmp(w->s + w->i, words[k], l)) {
                w->i += l;
                report(w, types[k], words[k], l);
                return 0;
            }
        }
        return -1;
    }
    default: {
        size_t start = w->i, len;
        while (w->i < w->n && (strchr("+-.eE", w->s[w->i]) || (w->s[w->i] >= '0' && w->s[w->i] <= '9')))
            w->i++;
        len = w->i - start;
        if (!len)
            return -1;
        if (len >= VAL_MAX)
            len = VAL_MAX - 1;
        memcpy(w->val, w->s + start, len);
        w->val[len] = 0;
        report(w, JW_NUMBER, w->val, len);
        return 0;
    }
    }
}

int jw_walk(const char *json, size_t n, jw_cb cb, void *ctx)
{
    static jw_t w;                          /* ~500 bytes: off the stack */

    memset(&w, 0, sizeof w);
    w.s = json;
    w.n = n;
    w.cb = cb;
    w.ctx = ctx;
    return value(&w);
}
