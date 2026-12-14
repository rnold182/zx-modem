/* svc_zxdb.c - the zxdb service (0x06): ZXDB, the Spectrum software
 * database (api.zxinfo.dk v5), as short records for the ZXDB Loader.
 *
 *   S [page:1] text \0   search 16K/48K software; reply type 9 (a page of
 *                        ZXDB_PAGE results: id, year, availability, title,
 *                        publisher)
 *   E [id:3]             one entry and its tape files; reply type 10
 *
 * The API's JSON (17 KB a search page, up to tens of KB an entry) lands in
 * the tape store's scratch half and is walked there (components/zxdb); the
 * Spectrum gets a few hundred bytes. A title whose rights holders refused
 * distribution lists no files: the service never offers it for loading.
 * The files are paths on spectrumcomputing.co.uk, for the tape service.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "zxdb.h"
#include "link.h"

enum { ERR_BAD_REPLY = 8, ERR_NOT_FOUND = 9 };

static const char *TAG = "zxdb";

static void ask(const char *url, bool entry, unsigned page)
{
    static uint8_t rec[3072];            /* a title with 12 files: ~2.9 KB */
    char msg[48];
    size_t len, n;
    int status = 0;
    const char *json = svc_tape_scratch_fetch(url, &len, &status, msg, sizeof msg);

    if (!json) {
        link_send_error_code(3, msg);       /* (msg says why: no Wi-Fi, timeout ...) */
        return;
    }
    if (status == 404) {
        svc_tape_scratch_done();
        link_send_error_http(ERR_NOT_FOUND, "Not in ZXDB", (uint16_t)status);
        return;
    }
    if (status < 200 || status > 299) {
        svc_tape_scratch_done();
        snprintf(msg, sizeof msg, "ZXDB says HTTP %d", status);
        link_send_error_http(ERR_BAD_REPLY, msg, (uint16_t)status);
        return;
    }
    n = entry ? zxdb_entry_record(json, len, rec, sizeof rec)
              : zxdb_search_records(json, len, page, rec, sizeof rec);
    svc_tape_scratch_done();
    if (!n) {
        link_send_error_code(ERR_BAD_REPLY, "Bad reply from ZXDB");
        return;
    }
    ESP_LOGI(TAG, "%u bytes of JSON -> %u bytes", (unsigned)len, (unsigned)n);
    link_send(entry ? RESP_ZXDB_ENTRY : RESP_ZXDB_LIST, rec, n, (uint16_t)status);
}

void svc_zxdb(uint8_t cmd, const uint8_t *args, size_t nargs)
{
    char url[512], text[64];

    if (cmd == 'S' && nargs >= 2) {
        size_t n = strnlen((const char *)args + 1, nargs - 1);
        if (!n || n >= sizeof text) {
            link_send_error_code(7, "Bad request");
            return;
        }
        memcpy(text, args + 1, n);
        text[n] = 0;
        if (!zxdb_search_url(url, sizeof url, text, args[0])) {
            link_send_error_code(7, "Bad request");
            return;
        }
        ESP_LOGI(TAG, "S page %u: %s", args[0], text);
        ask(url, false, args[0]);
    } else if (cmd == 'E' && nargs >= 3) {
        uint32_t id = args[0] | args[1] << 8 | (uint32_t)args[2] << 16;
        zxdb_entry_url(url, sizeof url, id);
        ESP_LOGI(TAG, "E %u", (unsigned)id);
        ask(url, true, 0);
    } else {
        link_send_error("Unknown request");
    }
}
