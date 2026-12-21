/* svc_http.c - the http service, 0x01 (docs/link-protocol.md 6.4).
 *
 * A web client for programs with their own rules: the client sends an
 * absolute address, the Accept header and the content types it refuses; the
 * modem fetches, follows redirects and filters by type before reading the
 * body. It never resolves relative links or looks inside the body: those
 * are the client's job (zx-vvv does them on the Spectrum).
 *
 * G: [flags][max lo][max hi][url] 0 [accept] 0 [refuse]
 *    -> url-info (type 3: final url, 0, content type), then body (type 0);
 *       or error [code][message].
 *    flags bit 1: one reply instead: body (type 0) whose data is
 *       [final url] 0 [content type] 0 [body], all within max. Every reply
 *       costs two tape blocks of ~2 s pilot each, so this saves two.
 *    flags bit 2 (with bit 1, firmware 0.13): a long page comes in two
 *       parts: the first (header bit 0 clear) is the strings and the first
 *       PROG_FIRST bytes of the page; the client shows its first screen,
 *       then asks for the rest with C. Only for pages over PROG_SPLIT.
 * C: the rest of such a page: body (type 0, final). Any other request
 *    (but system R) forgets it; then C gets error 8.
 * P: [flags][max lo][max hi][method][url] 0 [accept] 0 [refuse] 0 [data]
 *    sends a form (firmware 0.9): the data (already encoded by the client,
 *    application/x-www-form-urlencoded) goes after the address for method
 *    0 (GET: "?" or "&" if it has a query), or as the body for method 1
 *    (POST). The replies are G's.
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "fetch.h"
#include "netmgr.h"
#include "translit.h"
#include "link.h"

enum { HTTP_FLAG_ASCII = 0x01, HTTP_FLAG_ONE = 0x02, HTTP_FLAG_PROG = 0x04 };
enum { ERR_NO_WIFI = 1, ERR_BAD_REQUEST = 7, ERR_NO_REST = 8 };
/* A page is split only if the rest is worth the extra request (~1.5 s):
 * the first part = the strings + PROG_FIRST bytes, enough for a screen. */
enum { PROG_FIRST = 2048, PROG_SPLIT = 4096 };

/* The held-back rest of a page: in the fetch buffer until the next request. */
static struct {
    const uint8_t *data;
    size_t len;
    uint16_t status, total;
    uint8_t flags;
} s_rest;

void http_forget_rest(void)
{
    s_rest.data = NULL;
}
enum { METHOD_GET = 0, METHOD_POST = 1 };
#define FORM_TYPE "application/x-www-form-urlencoded"

static const char *TAG = "http";

/* Copies the 0-terminated field at *p (up to end) into dst; false if it
 * doesn't fit. A missing terminator at the end of the request is fine. */
static bool take_field(const uint8_t **p, const uint8_t *end, char *dst, size_t size)
{
    size_t n = 0;

    while (*p < end && **p) {
        if (n == size - 1)
            return false;
        dst[n++] = (char)*(*p)++;
    }
    dst[n] = 0;
    if (*p < end)
        (*p)++;                             /* the 0 */
    return true;
}

static bool is_absolute(const char *url)
{
    return strncasecmp(url, "http://", 7) == 0 || strncasecmp(url, "https://", 8) == 0;
}

/* G (form = false) and P (form = true): the request's arguments in a, n. */
static void http_fetch(const uint8_t *a, size_t n, bool form)
{
    static char url[4200];              /* a GET form's address with its data */
    char accept[80], refuse[120], msg[64];
    const uint8_t *p = a + (form ? 4 : 3), *end = a + n;
    uint8_t info[300 + 1 + sizeof ((fetch_result_t *)0)->ctype];
    fetch_result_t res;
    fetch_opts_t opts = { .accept = accept, .refuse = refuse };
    net_status_t st;
    size_t max, len, cap, ul, tl;
    uint8_t flags, *body = fetch_buffer(&cap);

    if (n < (form ? 5u : 4u) || !take_field(&p, end, url, 300) ||
        !take_field(&p, end, accept, sizeof accept) ||
        !take_field(&p, end, refuse, sizeof refuse)) {
        link_send_error_code(ERR_BAD_REQUEST, "Bad request");
        return;
    }
    if (form) {                         /* the rest is the form's data */
        size_t dl = (size_t)(end - p);
        if (a[3] == METHOD_POST) {
            opts.post = p;
            opts.post_len = dl;
            opts.post_type = FORM_TYPE;
        } else if (dl) {
            size_t ul0 = strlen(url);
            if (ul0 + 1 + dl >= sizeof url) {
                link_send_error_code(FETCH_ERR_ADDRESS, "Form too long");
                return;
            }
            url[ul0] = strchr(url, '?') ? '&' : '?';
            memcpy(url + ul0 + 1, p, dl);
            url[ul0 + 1 + dl] = 0;
        }
    }
    flags = a[0];
    max = a[1] | a[2] << 8;
    if (!is_absolute(url)) {
        link_send_error_code(FETCH_ERR_ADDRESS, "Bad address");
        return;
    }
    netmgr_status(&st);
    if (st.state != NET_CONNECTED) {
        link_send_error_code(ERR_NO_WIFI, "No Wi-Fi");
        return;
    }
    ESP_LOGI(TAG, "%s %s (accept '%s', refuse '%s', max %u)",
             !form ? "G" : opts.post ? "P post" : "P get", url, accept, refuse, (unsigned)max);
    if (fetch_get(url, &opts, body, cap, &res, msg, sizeof msg) != ESP_OK) {
        /* a refused type keeps the server's status: a 404 sent as an HTML
         * page is a 404 to the reader, not a type problem */
        link_send_error_http((uint8_t)res.err, msg,
                             res.err == FETCH_ERR_REFUSED ? (uint16_t)res.status : 0);
        return;
    }

    /* url-info: the final address and the type, then the body. */
    ul = strlen(res.url);
    if (ul > 300)
        ul = 300;
    tl = strlen(res.ctype);
    for (size_t i = 0; i < ul; i++)
        info[i] = res.url[i] > 32 && res.url[i] < 127 ? res.url[i] : '?';
    info[ul] = 0;
    memcpy(info + ul + 1, res.ctype, tl);
    len = flags & HTTP_FLAG_ASCII ? translit_utf8(body, res.len) : res.len;

    if (flags & HTTP_FLAG_ONE) {
        /* [url] 0 [type] 0 then the body, moved up in the same buffer */
        size_t pre = ul + 1 + tl + 1, room = max > pre ? max - pre : 0;

        if (room > cap - pre)
            room = cap - pre;
        if (len > room) {
            len = room;
            res.truncated = true;
        }
        memmove(body + pre, body, len);
        memcpy(body, info, ul + 1 + tl);
        body[pre - 1] = 0;
        len += pre;
        uint16_t total = len > 0xFFFF ? 0xFFFF : (uint16_t)len;
        uint8_t cut = res.truncated ? LINK_TRUNCATED : 0;

        if ((flags & HTTP_FLAG_PROG) && len - pre > PROG_SPLIT) {
            size_t first = pre + PROG_FIRST;

            s_rest.data = body + first;
            s_rest.len = len - first;
            s_rest.status = (uint16_t)res.status;
            s_rest.total = total;
            s_rest.flags = cut;
            link_send_ex(RESP_BODY, body, first, (uint16_t)res.status, total, cut | LINK_MORE);
            return;
        }
        link_send_ex(RESP_BODY, body, len, (uint16_t)res.status, total, cut);
        return;
    }

    link_send(RESP_URLINFO, info, ul + 1 + tl, (uint16_t)res.status);
    if (len > max) {
        len = max;
        res.truncated = true;
    }
    link_send_ex(RESP_BODY, body, len, (uint16_t)res.status,
                 len > 0xFFFF ? 0xFFFF : (uint16_t)len, res.truncated ? LINK_TRUNCATED : 0);
}

void svc_http(uint8_t cmd, const uint8_t *args, size_t nargs)
{
    if (cmd == 'G')
        http_fetch(args, nargs, false);
    else if (cmd == 'P')
        http_fetch(args, nargs, true);
    else if (cmd == 'C' && s_rest.data) {
        const uint8_t *d = s_rest.data;

        s_rest.data = NULL;
        link_send_ex(RESP_BODY, d, s_rest.len, s_rest.status, s_rest.total, s_rest.flags);
    }
    else if (cmd == 'C')
        link_send_error_code(ERR_NO_REST, "Page gone, reload");
    else
        link_send_error("Unknown request");
}
