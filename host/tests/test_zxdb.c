/* test_zxdb - the JSON walker and the zxdb records on small made-up replies:
 * escapes, \u, UTF-8 titles, nesting, a cut reply, a denied entry, and
 * which files count as tapes. Real API replies: host/tools/zxdbtest.py. */
#include <stdio.h>
#include <string.h>
#include "zxdb.h"

static int fails;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static char seen[2048];

static void cb(void *ctx, const char *path, int type, const char *v, size_t len)
{
    (void)ctx;
    snprintf(seen + strlen(seen), sizeof seen - strlen(seen), "%s=%d:%.*s;", path, type, (int)len, v);
}

int main(void)
{
    static const char doc[] =
        "{ \"a\": [1, -2.5e3, true, null, {\"b\": \"x\\\"y\\\\z\\/\\n\"}], \"c\": {}, "
        "\"d\": \"\\u00e9t\\u00e9\", \"e\": [] }";
    static const char search[] =
        "{\"hits\":{\"total\":{\"value\":94},\"hits\":["
        "{\"_id\":\"0003012\",\"_source\":{\"title\":\"Manic Miner\",\"originalYearOfRelease\":1983,"
        "\"availability\":\"Distribution denied - still for sale\",\"publishers\":[{\"name\":\"Bug-Byte\"}]}},"
        "{\"_id\":\"0036932\",\"_source\":{\"title\":\"Caf\\u00e9 \xc3\xa9t\xc3\xa9\",\"originalYearOfRelease\":null,"
        "\"availability\":\"Available\",\"publishers\":[{\"name\":null}]}}]}}";
    static const char entry_ok[] =
        "{\"_id\":\"0009332\",\"_source\":{\"title\":\"Dizzy\",\"originalYearOfRelease\":1987,"
        "\"machineType\":\"ZX-Spectrum 48K\",\"genre\":\"Arcade Game: Maze\",\"availability\":\"Available\","
        "\"publishers\":[{\"name\":\"Code Masters\"}],\"releases\":[{\"releaseSeq\":0,"
        "\"publishers\":[{\"name\":\"Code Masters\"}],\"yearOfRelease\":1987,\"files\":["
        "{\"path\":\"/pub/sinclair/games/d/Dizzy.tzx.zip\",\"size\":40000,\"format\":\"Perfect tape (TZX)\",\"comments\":null},"
        "{\"path\":\"/pub/sinclair/games/d/Dizzy.z80.zip\",\"size\":30000},"
        "{\"path\":\"/denied/entries/x.tap.zip\",\"size\":1},"
        "{\"path\":\"/zxdb/sinclair/entries/0009332/Dizzy.TAP.ZIP\",\"size\":12,\"comments\":\"128K\"}]}]}}";
    static const char entry_denied[] =
        "{\"_id\":\"0003012\",\"_source\":{\"title\":\"Manic Miner\",\"availability\":\"Distribution denied - still for sale\","
        "\"releases\":[{\"files\":[{\"path\":\"/pub/sinclair/games/m/ManicMiner.tzx.zip\",\"size\":14220}]}]}}";
    uint8_t rec[1024];
    size_t n;
    char url[512];

    CHECK(jw_walk(doc, strlen(doc), cb, NULL) == 0);
    CHECK(strstr(seen, "a.0=1:1;a.1=1:-2.5e3;a.2=2:true;a.3=4:null;") != NULL);
    CHECK(strstr(seen, "a.4.b=0:x\"y\\z/\n;") != NULL);
    CHECK(strstr(seen, "d=0:\xc3\xa9t\xc3\xa9;") != NULL);
    seen[0] = 0;
    CHECK(jw_walk(doc, 20, cb, NULL) == -1);            /* cut short */
    CHECK(strstr(seen, "a.0=1:1;") != NULL);

    n = zxdb_search_records(search, strlen(search), 2, rec, sizeof rec);
    CHECK(n > 0);
    CHECK(rec[0] == 94 && rec[1] == 0 && rec[2] == 2 && rec[3] == 2);
    CHECK(rec[4] == (3012 & 0xFF) && rec[9] == ZXDB_DENIED);
    CHECK(rec[10] == 11 && !memcmp(rec + 11, "Manic Miner", 11));
    /* second: year 0, available, title translit, no publisher */
    {
        const uint8_t *p = rec + 4 + 6 + 1 + 11 + 1 + 8;
        CHECK(p[3] == 0 && p[4] == 0 && p[5] == ZXDB_AVAILABLE);
        CHECK(p[6] == 8 && !memcmp(p + 7, "Cafe ete", 8));
    }
    CHECK(zxdb_search_records("{\"x\":1}", 7, 0, rec, sizeof rec) == 0);

    n = zxdb_entry_record(entry_ok, strlen(entry_ok), rec, sizeof rec);
    CHECK(n > 0);
    {
        const uint8_t *p = rec + 6;
        p += 1 + p[0];                      /* title */
        p += 1 + p[0];                      /* publisher */
        CHECK(p[0] == 3 && !memcmp(p + 1, "48K", 3));
        p += 1 + p[0];
        p += 1 + p[0];                      /* genre */
        CHECK(p[0] == 3);                   /* the tzx, the TAP, then the z80; not denied/ */
        p++;
        CHECK(p[0] == ZXDB_TZX && (p[1] | p[2] << 8 | p[3] << 16) == 40000 && (p[4] | p[5] << 8) == 1987);
        for (int k = 0; k < 2; k++) {       /* past the tzx and the TAP */
            p += 6;
            p += 1 + p[0];                  /* publisher */
            p += 1 + p[0];                  /* comment */
            p += 1 + p[0];                  /* path */
        }
        CHECK(p[0] == ZXDB_Z80 && (p[1] | p[2] << 8 | p[3] << 16) == 30000);
    }
    n = zxdb_entry_record(entry_denied, strlen(entry_denied), rec, sizeof rec);
    CHECK(n > 0 && rec[5] == ZXDB_DENIED && rec[n - 1] == 0);   /* no files offered */

    CHECK(zxdb_search_url(url, sizeof url, "jet set/w", 1) > 0);
    CHECK(strstr(url, "/search/jet%20set%2Fw?size=10&offset=1&") != NULL);
    CHECK(zxdb_entry_url(url, sizeof url, 3012) > 0 && strstr(url, "/entries/0003012"));

    printf(fails ? "zxdb: %d failure(s)\n" : "zxdb: OK\n", fails);
    return fails != 0;
}
