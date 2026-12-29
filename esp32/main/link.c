/* link.c - request/response link over the tape signal (docs/link-protocol.md).
 *
 * Requests arrive from the RX task through a queue; this task decodes them,
 * dispatches on [service][command] and sends the response as header + data
 * block pairs. Tapes for the PLAY button go through the same queue, so the
 * transmitter only ever has one user.
 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "tape.h"
#include "tapeio.h"
#include "apps.h"
#include "fetch.h"
#include "netmgr.h"
#include "translit.h"
#include "link.h"

#define REQ_MAX       4098          /* flag + 4096 payload + checksum (a form) */
#define CHUNK_MAX    0xFFFF        /* a reply is one chunk (the header's 16-bit length) */
/* The receiver stays off a little after TX, against our own edges echoing
 * back (EAR and MIC share the ULA's pin). It starts after the last block's
 * pause, which is silent already, so it can be short: the client may send
 * its next request at once, with a pilot of only 1024 pulses (~0.63 s,
 * zx/lib/net.asm LINK_PILOT), and at most pause + guard (200 + 100 ms) of
 * it goes unheard. */
#define ECHO_GUARD_MS 100

enum { SVC_SYSTEM = 0x00, SVC_HTTP = 0x01, SVC_BASIC = 0x03, SVC_TAPE = 0x05, SVC_ZXDB = 0x06 };
enum { HDR_FLAG = 0x90, DATA_FLAG = 0x91, FINAL = 0x01 };

typedef struct {
    bool is_tape;
    uint16_t len;
    union {
        uint8_t req[REQ_MAX];
        struct {
            const uint8_t *data;
            const char *name;
            const uint8_t *fast;        /* the fast start: a code block after it */
            uint16_t fast_len;
        } tape;
    };
} job_t;

/* Responses: ROM timing, 200 ms after each block for the Spectrum to react.
 * The pilot can't be much shorter: after the first edge LD-BYTES waits almost
 * 1 s on purpose, then wants 256 pairs of pilot pulses, so anything under
 * ~2200 pulses is over before it is heard. A shorter pilot needs our own
 * loader (M6). */
static const tape_timing_t s_reply_timing = {
    .pilot = 2168, .sync1 = 667, .sync2 = 735, .zero = 855, .one = 1710,
    .pilot_header = 3223, .pilot_data = 3223, .pause_ms = 200,
};

/* Fast replies (M9b): for a request with flag 0x81, four times the ROM's
 * speed, a 256-pulse pilot (~0.04 s) and short pauses; the menu's loader
 * (zx/lib/turbo.asm) is set up for exactly these (docs/link-protocol.md
 * 2.1). The 48K loaded them without an error in the M9a speed test. */
static const tape_timing_t s_fast_timing = {
    .pilot = 542, .sync1 = 167, .sync2 = 184, .zero = 214, .one = 428,
    .pilot_header = 256, .pilot_data = 256, .pause_ms = 50,
};

static const char *TAG = "link";
static const tape_timing_t *s_timing = &s_reply_timing;    /* this reply's */

/* The last reply, kept for system R (resend at ROM speed after a fast reply
 * didn't load): never fetched again, so a form is never sent twice. */
static struct {
    uint8_t *data;
    size_t len;
    uint8_t type, flags;
    uint16_t http, field45;
    bool valid;
} s_last;
static bool s_resending;
static QueueHandle_t s_jobs;
static volatile bool s_sending;

/* One tape block. Every block costs a ~2 s pilot, so replies use few,
 * large blocks; tapeio_tx_block returns once the block has gone out. */
static void send_block(uint8_t flag, const uint8_t *p, size_t n)
{
    uint8_t *blk = malloc(n + 2);
    size_t len;

    if (!blk) {
        ESP_LOGE(TAG, "no memory for a %u-byte block", (unsigned)n);
        return;
    }
    len = tape_make_block(flag, p, n, blk, n + 2);
    ESP_ERROR_CHECK(tapeio_tx_block(blk, len, s_timing));
    free(blk);
}

const tape_timing_t *link_fast_timing(void)
{
    return &s_fast_timing;
}

/* field45 goes into header bytes 4-5: the total length, or for an overlay
 * its load address. flags are ORed into every header (LINK_TRUNCATED). */
void link_send_ex(uint8_t type, const uint8_t *data, size_t len,
                  uint16_t http, uint16_t field45, uint8_t flags)
{
    /* Every block costs a ~2 s pilot, so a reply goes as one chunk: a header
     * and one data block. (No re-send command yet, so smaller chunks would
     * only add pilots; revisit if tape errors show up.) */
    size_t chunk = CHUNK_MAX;
    size_t off = 0;
    uint8_t idx = 0;

    if (!s_resending) {                     /* keep a copy for system R */
        free(s_last.data);
        s_last.data = len ? malloc(len) : NULL;
        s_last.valid = !len || s_last.data;
        if (s_last.data)
            memcpy(s_last.data, data, len);
        s_last.len = len;
        s_last.type = type;
        s_last.flags = flags;
        s_last.http = http;
        s_last.field45 = field45;
    }

    do {
        size_t n = len - off > chunk ? chunk : len - off;
        size_t total = field45;
        uint8_t hdr[10] = {
            type, (uint8_t)((off + n == len && !(flags & LINK_MORE) ? FINAL : 0)
                            | (flags & ~LINK_MORE)),
            (uint8_t)n, (uint8_t)(n >> 8),
            (uint8_t)total, (uint8_t)(total >> 8),
            idx, PROTO_VERSION,
            (uint8_t)http, (uint8_t)(http >> 8),
        };
        send_block(HDR_FLAG, hdr, sizeof hdr);
        if (n)
            send_block(DATA_FLAG, data + off, n);
        off += n;
        idx++;
    } while (off < len);
}

void link_send(uint8_t type, const uint8_t *data, size_t len, uint16_t http)
{
    link_send_ex(type, data, len, http, len > 0xFFFF ? 0xFFFF : (uint16_t)len, 0);
}

void link_send_error(const char *msg)
{
    ESP_LOGW(TAG, "error reply: %s", msg);
    link_send(RESP_ERROR, (const uint8_t *)msg, strlen(msg), 0);
}

void link_send_error_code(uint8_t code, const char *msg)
{
    link_send_error_http(code, msg, 0);
}

void link_send_error_http(uint8_t code, const char *msg, uint16_t http)
{
    uint8_t d[1 + 40];
    size_t n = strlen(msg) < sizeof d - 1 ? strlen(msg) : sizeof d - 1;

    ESP_LOGW(TAG, "error reply: %u %s (HTTP %u)", code, msg, http);
    d[0] = code;
    memcpy(d + 1, msg, n);
    link_send(RESP_ERROR, d, n + 1, http);
}

/* V: modem status, then the app list for the menu:
 * [count] and per app [id][kind][flags (bit 0 available)][len][name]. */
static void reply_info(void)
{
    net_status_t st;
    uint8_t d[19 + 32 + 1 + 8 * (4 + 24)];
    size_t n, len, count;
    const app_t *apps = apps_list(&count);

    netmgr_status(&st);
    d[0] = FW_VERSION_MAJOR;
    d[1] = FW_VERSION_MINOR;
    d[2] = PROTO_VERSION;
    d[3] = (uint8_t)st.state;
    memcpy(d + 4, st.ip, 4);
    d[8] = (uint8_t)st.rssi;
    d[9] = st.clock_valid;
    d[10] = (uint8_t)(st.local.tm_year + 1900);
    d[11] = (uint8_t)((st.local.tm_year + 1900) >> 8);
    d[12] = (uint8_t)(st.local.tm_mon + 1);
    d[13] = (uint8_t)st.local.tm_mday;
    d[14] = (uint8_t)st.local.tm_hour;
    d[15] = (uint8_t)st.local.tm_min;
    d[16] = (uint8_t)st.local.tm_sec;
    d[17] = (uint8_t)(st.local.tm_wday | (st.low_power ? 0x80 : 0));
    n = strlen(st.ssid);
    d[18] = (uint8_t)n;
    for (size_t i = 0; i < n; i++)          /* the Spectrum only shows ASCII */
        d[19 + i] = st.ssid[i] >= 32 && st.ssid[i] < 127 ? st.ssid[i] : '?';
    len = 19 + n;
    if (count > 8)
        count = 8;
    d[len++] = (uint8_t)count;
    for (size_t i = 0; i < count; i++) {
        size_t nl = strlen(apps[i].name);
        if (nl > 24)
            nl = 24;
        d[len++] = apps[i].id;
        d[len++] = apps[i].kind;
        d[len++] = apps[i].code ? 1 : 0;
        d[len++] = (uint8_t)nl;
        memcpy(d + len, apps[i].name, nl);
        len += nl;
    }
    ESP_LOGI(TAG, "info: Wi-Fi %d, clock %s, %02d:%02d:%02d, %u app(s)", st.state,
             st.clock_valid ? "set" : "not set", st.local.tm_hour, st.local.tm_min,
             st.local.tm_sec, (unsigned)count);
    link_send(RESP_INFO, d, len, 0);
}

/* L: scan (rescan = false: the last scan again, with fresh marks).
 * Records [rssi][authmode][flags][len][name], strongest first; flags bit 0
 * saved, bit 1 connected. Names are shown as ASCII; the real ones stay here
 * for J and F. */
static void reply_netlist(bool rescan)
{
    static uint8_t d[NET_SCAN_MAX * 36];
    const net_ap_t *list;
    int n = rescan ? netmgr_scan(&list) : netmgr_last_scan(&list);
    size_t len = 0;

    if (n < 0) {
        link_send_error("Scan failed");
        return;
    }
    for (int i = 0; i < n; i++) {
        size_t sl = strlen(list[i].ssid);
        d[len++] = (uint8_t)list[i].rssi;
        d[len++] = list[i].authmode;
        d[len++] = (list[i].saved ? 1 : 0) | (list[i].connected ? 2 : 0);
        d[len++] = (uint8_t)sl;
        for (size_t k = 0; k < sl; k++)
            d[len++] = list[i].ssid[k] >= 32 && list[i].ssid[k] < 127 ? list[i].ssid[k] : '?';
    }
    link_send(RESP_NETLIST, d, len, 0);
}

/* J: [index][password...] joins scan entry index; [0xFF][name][0][password...]
 * joins a network by name (a hidden one). An empty password for a saved
 * network means its saved one. */
static void reply_join(const uint8_t *a, size_t n)
{
    char ssid[33] = "", pass[65] = "", msg[40];
    net_status_t st;
    size_t i = 1, k = 0;
    esp_err_t err;

    if (n < 1) {
        link_send_error("Bad request");
        return;
    }
    if (a[0] == 0xFF) {
        while (i < n && a[i] && k < sizeof ssid - 1)
            ssid[k++] = (char)a[i++];
        i++;                                /* the 0 after the name */
    }
    for (k = 0; i < n && k < sizeof pass - 1; )
        pass[k++] = (char)a[i++];
    err = a[0] == 0xFF ? netmgr_join(ssid, pass, msg, sizeof msg)
                       : netmgr_join_index(a[0], pass, msg, sizeof msg);
    memset(pass, 0, sizeof pass);
    if (err != ESP_OK) {
        link_send_error(msg);
        return;
    }
    netmgr_status(&st);
    link_send(RESP_WIFI, st.ip, 4, 0);
}

/* F: [index] forgets scan entry index's saved network; replies with the
 * list again (not rescanned), so the marks update. */
static void reply_forget(const uint8_t *a, size_t n)
{
    if (n < 1 || netmgr_forget_index(a[0]) != ESP_OK) {
        link_send_error("Not saved");
        return;
    }
    reply_netlist(false);
}

/* O: [id] -> that app's code (type 6), header bytes 4-5 = load address. */
static void reply_overlay(const uint8_t *a, size_t n)
{
    const app_t *app = n < 1 ? NULL : apps_find(a[0]);

    if (!app) {
        link_send_error("No such app");
        return;
    }
    if (!app->code) {
        link_send_error("Coming soon");
        return;
    }
    ESP_LOGI(TAG, "app %u: %s, %u bytes", app->id, app->name,
             (unsigned)(app->code_end - app->code));
    link_send_ex(RESP_OVERLAY, app->code, app->code_end - app->code, 0, app->addr, 0);
}

/* basic F: [max lo][max hi][url...] -> body (type 0) as ASCII, at most max
 * bytes, with the HTTP status; error only when there is no answer at all. */
static void reply_basic_fetch(const uint8_t *a, size_t n)
{
    static const fetch_opts_t opts = { .accept = "*/*" };
    char url[300], msg[40];
    fetch_result_t res;
    net_status_t st;
    size_t max, len, cap;
    uint8_t *body = fetch_buffer(&cap);

    if (n < 3) {
        link_send_error("No address");
        return;
    }
    max = a[0] | a[1] << 8;
    len = n - 2 < sizeof url - 1 ? n - 2 : sizeof url - 1;
    memcpy(url, a + 2, len);
    url[len] = 0;
    netmgr_status(&st);
    if (st.state != NET_CONNECTED) {
        link_send_error("No Wi-Fi");
        return;
    }
    if (fetch_get(url, &opts, body, cap, &res, msg, sizeof msg) != ESP_OK) {
        link_send_error(msg);
        return;
    }
    len = translit_utf8(body, res.len);
    if (len > max) {
        len = max;
        res.truncated = true;
    }
    link_send_ex(RESP_BODY, body, len, (uint16_t)res.status,
                     len > 0xFFFF ? 0xFFFF : (uint16_t)len, res.truncated ? LINK_TRUNCATED : 0);
}

/* The test pattern of T (and of apps/linktest): 16 bytes each of 0x00, 0xFF
 * and 0x55 (long runs of 0 and 1 bits, then alternating), then an 8-bit
 * LFSR started at seed (never 0). */
static void test_pattern(uint8_t *p, size_t n, uint8_t seed)
{
    uint8_t x = seed ? seed : 1;

    for (size_t i = 0; i < n; i++) {
        if (i < 48) {
            p[i] = i < 16 ? 0x00 : i < 32 ? 0xFF : 0x55;
            continue;
        }
        x = (x & 1) ? (uint8_t)((x >> 1) ^ 0xB8) : (uint8_t)(x >> 1);
        p[i] = x;
    }
}

/* T: [zero:2][one:2][pilot:2][sync1:2][sync2:2][pilots:2][len:2][seed]
 * (T-states, pulses, bytes) -> one block, flag 0x91, of len bytes of the
 * test pattern with those pulse lengths, and no header block (the caller
 * knows the length). For measuring how fast a loader can go (M9a). */
static void reply_test_signal(const uint8_t *a, size_t n)
{
    static uint8_t blk[8192 + 2];
    static uint8_t payload[8192];
    tape_timing_t tm;
    size_t len;

    if (n < 15) {
        link_send_error("Bad request");
        return;
    }
    tm.zero = a[0] | a[1] << 8;
    tm.one = a[2] | a[3] << 8;
    tm.pilot = a[4] | a[5] << 8;
    tm.sync1 = a[6] | a[7] << 8;
    tm.sync2 = a[8] | a[9] << 8;
    tm.pilot_header = tm.pilot_data = a[10] | a[11] << 8;
    tm.pause_ms = 200;
    len = a[12] | a[13] << 8;
    if (len < 1 || len > sizeof payload || tm.zero < 50 || tm.one < 50 || tm.pilot < 50 ||
        tm.sync1 < 50 || tm.sync2 < 50 || tm.pilot_data < 16) {
        link_send_error("Bad request");
        return;
    }
    test_pattern(payload, len, a[14]);
    len = tape_make_block(DATA_FLAG, payload, len, blk, sizeof blk);
    ESP_LOGI(TAG, "test signal: %u bytes, pulses %u/%u T, pilot %u x %u T",
             (unsigned)(len - 2), tm.zero, tm.one, tm.pilot_data, tm.pilot);
    ESP_ERROR_CHECK(tapeio_tx_block(blk, len, &tm));
}

/* R: the last reply again, at ROM speed. */
static void reply_resend(void)
{
    if (!s_last.valid) {
        link_send_error("Nothing to resend");
        return;
    }
    ESP_LOGI(TAG, "resending the last reply (type %u, %u bytes) at ROM speed",
             s_last.type, (unsigned)s_last.len);
    s_resending = true;
    link_send_ex(s_last.type, s_last.data, s_last.len, s_last.http, s_last.field45, s_last.flags);
    s_resending = false;
}

static void handle_request(const uint8_t *blk, size_t len)
{
    /* blk = flag, payload, checksum; payload = service, command, arguments */
    if (len < 4) {
        link_send_error("Bad request");
        return;
    }
    uint8_t svc = blk[1], cmd = blk[2];
    const uint8_t *args = blk + 3;
    size_t nargs = len - 4;

    /* flag 0x81: the client loads fast replies (firmware 0.10) */
    s_timing = blk[0] == 0x81 ? &s_fast_timing : &s_reply_timing;

    ESP_LOGI(TAG, "request: service %u, command '%c', %u byte(s) of arguments%s",
             svc, cmd >= 32 && cmd < 127 ? cmd : '?', (unsigned)nargs,
             blk[0] == 0x81 ? ", fast reply" : "");
    if (!(svc == SVC_HTTP && cmd == 'C') && !(svc == SVC_SYSTEM && cmd == 'R'))
        http_forget_rest();                 /* the fetch buffer is reused */
    if (svc == SVC_BASIC && cmd == 'F')
        reply_basic_fetch(args, nargs);
    else if (svc == SVC_HTTP)
        svc_http(cmd, args, nargs);
    else if (svc == SVC_TAPE)
        svc_tape(cmd, args, nargs);
    else if (svc == SVC_ZXDB)
        svc_zxdb(cmd, args, nargs);
    else if (svc != SVC_SYSTEM)
        link_send_error("Unknown request");
    else if (cmd == 'V')
        reply_info();
    else if (cmd == 'L')
        reply_netlist(true);
    else if (cmd == 'F')
        reply_forget(args, nargs);
    else if (cmd == 'J')
        reply_join(args, nargs);
    else if (cmd == 'O')
        reply_overlay(args, nargs);
    else if (cmd == 'T')
        reply_test_signal(args, nargs);
    else if (cmd == 'R') {
        s_timing = &s_reply_timing;
        reply_resend();
    }
    else
        link_send_error("Unknown request");
}

/* The fast start (M9c): its BASIC loader goes at ROM speed with a shorter
 * header pilot (2 s, like a data block's: the ROM is already waiting after
 * LOAD "") and half-second pauses, enough for each part to start. */
static const tape_timing_t s_boot_timing = {
    .pilot = 2168, .sync1 = 667, .sync2 = 735, .zero = 855, .one = 1710,
    .pilot_header = 3223, .pilot_data = 3223, .pause_ms = 500,
};

/* A .tap image at ROM speed; for the fast start, then its code as one block
 * with flag 0xFF at the fast replies' timing (zx/boot/boot.asm loads it). */
static void play_tape(const job_t *job)
{
    tapfile_reader_t r;
    const uint8_t *blk;
    size_t len;

    ESP_LOGI(TAG, "PLAY: %s", job->tape.name);
    tapfile_reader_init(&r, job->tape.data, job->len);
    while (tapfile_next(&r, &blk, &len) == 1) {
        ESP_LOGI(TAG, "TX block: flag %02X, %u bytes", blk[0], (unsigned)len);
        ESP_ERROR_CHECK(tapeio_tx_block(blk, len,
                                        job->tape.fast ? &s_boot_timing : &tape_timing_rom));
    }
    if (job->tape.fast) {
        uint8_t *b = malloc(job->tape.fast_len + 2u);

        if (!b) {
            ESP_LOGE(TAG, "no memory for the fast block");
            return;
        }
        len = tape_make_block(0xFF, job->tape.fast, job->tape.fast_len, b,
                              job->tape.fast_len + 2u);
        ESP_LOGI(TAG, "TX block: flag FF, %u bytes, fast", (unsigned)len);
        ESP_ERROR_CHECK(tapeio_tx_block(b, len, &s_fast_timing));
        free(b);
    }
    ESP_LOGI(TAG, "PLAY: done");
}

static void link_task(void *arg)
{
    static job_t job;

    (void)arg;
    for (;;) {
        xQueueReceive(s_jobs, &job, portMAX_DELAY);
        s_sending = true;
        tapeio_rx_enable(false);
        if (job.is_tape && !job.tape.data)
            svc_tape_resume();              /* PLAY at a tape's stop */
        else if (job.is_tape)
            play_tape(&job);
        else
            handle_request(job.req, job.len);
        vTaskDelay(pdMS_TO_TICKS(ECHO_GUARD_MS));
        xQueueReset(s_jobs);                /* drop anything heard meanwhile */
        tapeio_rx_enable(true);
        s_sending = false;
    }
}

esp_err_t link_start(void)
{
    s_jobs = xQueueCreate(2, sizeof(job_t));
    if (!s_jobs || xTaskCreate(link_task, "link", 10240, NULL, 6, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void link_post_request(const uint8_t *blk, size_t len)
{
    static job_t job;                       /* only the RX task calls this */

    if (len > REQ_MAX) {
        ESP_LOGW(TAG, "request too long (%u bytes), ignored", (unsigned)len);
        return;
    }
    job.is_tape = false;
    job.len = (uint16_t)len;
    memcpy(job.req, blk, len);
    if (xQueueSend(s_jobs, &job, 0) != pdTRUE)
        ESP_LOGW(TAG, "busy, request dropped");
}

void link_post_tape(const uint8_t *tap, size_t len, const char *name)
{
    link_post_boot(tap, len, NULL, 0, name);
}

void link_post_boot(const uint8_t *tap, size_t len, const uint8_t *code, size_t code_len,
                    const char *name)
{
    /* static: a job holds a 4 KB request buffer (firmware 0.9), more than the
     * main task's stack; only the main task (the PLAY button) calls this, and
     * the queue copies the job. */
    static job_t job;

    job.is_tape = true;
    job.len = (uint16_t)len;
    job.tape.data = tap;
    job.tape.name = name;
    job.tape.fast = code;
    job.tape.fast_len = (uint16_t)code_len;
    if (s_sending || xQueueSend(s_jobs, &job, 0) != pdTRUE)
        ESP_LOGW(TAG, "busy, PLAY ignored");
}

void link_post_resume(void)
{
    link_post_boot(NULL, 0, NULL, 0, "the tape, going on");
}

bool link_sending(void)
{
    return s_sending;
}
