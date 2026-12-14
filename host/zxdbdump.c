/* zxdbdump - the zxdb service's records from a saved API reply, as text.
 *
 *   zxdbdump search FILE.json [page]     one line per result
 *   zxdbdump entry FILE.json             the entry, then one line per file
 *   zxdbdump url TEXT [page]             the search address
 *
 * Fields are separated by '|'; host/tools/zxdbtest.py reads this.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zxdb.h"

static char json[1 << 20];
static uint8_t rec[8192];

static unsigned u(const uint8_t *p, int n)
{
    unsigned v = 0;

    while (n--)
        v = v << 8 | p[n];
    return v;
}

/* A length-prefixed string at *p; moves *p on. */
static void str(const uint8_t **p, const char *sep)
{
    unsigned n = *(*p)++;

    printf("%.*s%s", (int)n, (const char *)*p, sep);
    *p += n;
}

static const uint8_t *head(const uint8_t *p)
{
    printf("%u|%u|%u|", u(p, 3), u(p + 3, 2), p[5]);
    p += 6;
    str(&p, "|");
    str(&p, "");
    return p;
}

int main(int argc, char **argv)
{
    FILE *f;
    size_t n, len;
    const uint8_t *p;

    if (argc >= 3 && !strcmp(argv[1], "url")) {
        static char url[1024];
        if (!zxdb_search_url(url, sizeof url, argv[2], argc > 3 ? (unsigned)atoi(argv[3]) : 0))
            return 1;
        puts(url);
        return 0;
    }
    if (argc < 3 || !(f = fopen(argv[2], "rb"))) {
        fprintf(stderr, "usage: zxdbdump search|entry FILE.json [page] | url TEXT [page]\n");
        return 2;
    }
    n = fread(json, 1, sizeof json, f);
    fclose(f);
    if (!strcmp(argv[1], "search")) {
        len = zxdb_search_records(json, n, argc > 3 ? (unsigned)atoi(argv[3]) : 0, rec, sizeof rec);
        if (!len)
            return 1;
        printf("total %u page %u count %u (%u bytes)\n", u(rec, 2), rec[2], rec[3], (unsigned)len);
        p = rec + 4;
        for (unsigned i = 0; i < rec[3]; i++) {
            p = head(p);
            printf("\n");
        }
    } else {
        unsigned files;
        len = zxdb_entry_record(json, n, rec, sizeof rec);
        if (!len)
            return 1;
        p = head(rec);
        printf("|");
        str(&p, "|");
        str(&p, "\n");
        files = *p++;
        printf("files %u (%u bytes)\n", files, (unsigned)len);
        for (unsigned i = 0; i < files; i++) {
            printf("%u|%u|%u|", p[0], u(p + 1, 3), u(p + 4, 2));
            p += 6;
            str(&p, "|");
            str(&p, "|");
            str(&p, "\n");
        }
    }
    return 0;
}
