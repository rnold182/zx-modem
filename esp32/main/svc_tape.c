/* svc_tape.c - the tape service (0x05): fetch a tape image and play it.
 *
 *   L url      fetch a .tap or .tzx (or a .zip holding one), check that every
 *              block can be played, keep it; reply `tape` (type 8):
 *              [format 1 tap, 2 tzx][blocks:2][seconds:2][stops:1] name
 *   P          play the kept tape from the start: no reply, the tape itself
 *              follows ~1 s after the request (the client starts LOAD "")
 *
 * Snapshots (ZXDB Loader Z5): L takes a 48K .z80 or .sna too (format 3); it
 * is read into a RAM image and planned (components/snap). Then
 *   S          reply `snap` (type 11): [E:2] the loader stub, relocated for
 *              E; the client moves it there and runs it
 *   M          the stub asks for the memory: no reply, the two memory blocks
 *              (fast timing), again whenever the stub asks (a block that
 *              didn't load)
 *
 * At a "stop the tape" point (multi-load games) playing stops; PLAY on the
 * modem goes on from there (svc_tape_resume). The modem knows nothing about
 * where the address came from (ZXDB or anywhere else).
 *
 * Storage: the 1 MB "tapes" flash partition (partitions.csv). The download
 * streams into its first half; a zip is inflated piece by piece into the
 * second half (only the 32 KB window and the decoder's state in RAM); the
 * tape is played from flash through the memory map. Every download erases
 * just the sectors it writes, so the last game is wiped by the next one.
 * Without the partition (the old partition table) a small tape still works
 * from RAM: the download in the 32 KB fetch buffer, the tape on the heap.
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "miniz.h"
#include "snap.h"
#include "tape.h"
#include "tapeio.h"
#include "fetch.h"
#include "link.h"

#define START_MS    1000            /* after P: the client's LOAD "" is ready */
#define M_DELAY_MS  200             /* after M: the stub is in its loader */
#define PART_SUBTYPE 0x40           /* "tapes" in partitions.csv */
#define HALF        (512 * 1024)    /* download | tape */
#define SECTOR      4096
#define WINDOW      32768           /* deflate's window (TINFL_LZ_DICT_SIZE) */
#define SNAP_IMG    (HALF + 256 * 1024)   /* a snapshot's RAM image, in the tape
                                     *   half after the file (which must be
                                     *   smaller): a ZXDB search, which uses
                                     *   the download half, leaves it alone */

enum { ERR_NOT_TAPE = 8, ERR_TOO_BIG = 9, ERR_BLOCK = 10, ERR_NO_TAPE = 11, ERR_SNAP = 12 };

extern const uint8_t snapstub_start[] asm("_binary_snapstub_bin_start");
extern const uint8_t snapstub_end[] asm("_binary_snapstub_bin_end");

static struct {
    bool ready;
    snap_regs_t regs;
    snap_plan_t plan;
    snap_img_t img;
    uint8_t stub[512];
    size_t stub_len;
    esp_partition_mmap_handle_t map;
    bool mapped;
    int block;                      /* M: the block being played */
    tape_enc_t enc;
    bool enc_on;
} s_snap;

static const char *TAG = "tape";

static struct {
    const uint8_t *data;            /* the tape: mapped flash, or the heap */
    size_t len;
    esp_partition_mmap_handle_t map;
    bool mapped;
    uint8_t *ram;                   /* the heap copy (no partition) */
    tzx_t player;
    bool paused;                    /* stopped at a "stop the tape" point */
} s_tape;

static const esp_partition_t *s_part;

/* One half of the partition, written from the start; sectors are erased
 * just ahead of the data. */
typedef struct {
    size_t base, len, erased;
} flash_out_t;

static uint32_t rd(const uint8_t *p, int n)
{
    uint32_t v = 0;

    while (n--)
        v = v << 8 | p[n];
    return v;
}

static bool ends_with(const char *s, size_t n, const char *ext)
{
    size_t e = strlen(ext);

    if (n < e)
        return false;
    for (size_t i = 0; i < e; i++)
        if (tolower((unsigned char)s[n - e + i]) != ext[i])
            return false;
    return true;
}

static esp_err_t out_write(flash_out_t *o, const uint8_t *p, size_t n)
{
    esp_err_t err = ESP_OK;
    size_t need = (o->len + n + SECTOR - 1) / SECTOR * SECTOR;

    if (o->len + n > HALF)
        return ESP_ERR_NO_MEM;
    if (need > o->erased) {
        err = esp_partition_erase_range(s_part, o->base + o->erased, need - o->erased);
        o->erased = need;
    }
    if (err == ESP_OK && n)
        err = esp_partition_write(s_part, o->base + o->len, p, n);
    o->len += n;
    return err;
}

/* fetch's sink: the download into the first half, in arrival order. */
static esp_err_t dl_sink(void *arg, size_t off, const uint8_t *data, size_t len)
{
    (void)off;
    return out_write(arg, data, len);
}

static void snap_drop(void)
{
    if (s_snap.mapped)
        esp_partition_munmap(s_snap.map);
    s_snap.mapped = false;
    s_snap.ready = false;
}

static void unmap(void)
{
    snap_drop();
    if (s_tape.mapped)
        esp_partition_munmap(s_tape.map);
    s_tape.mapped = false;
    free(s_tape.ram);
    s_tape.ram = NULL;
    s_tape.data = NULL;
    s_tape.paused = false;
}

static const uint8_t *map(size_t base, size_t len)
{
    const void *p;

    if (s_tape.mapped)
        esp_partition_munmap(s_tape.map);
    s_tape.mapped = esp_partition_mmap(s_part, base, len ? len : 1, ESP_PARTITION_MMAP_DATA,
                                       &p, &s_tape.map) == ESP_OK;
    return s_tape.mapped ? p : NULL;
}

/* A zip's first .tzx or .tap: where its data is, how it is stored. */
typedef struct {
    const uint8_t *data;
    size_t csize, usize;
    unsigned method;
    uint32_t crc;
} zip_entry_t;

static bool zip_find(const uint8_t *z, size_t n, zip_entry_t *e, char *name, size_t name_size,
                     char *msg, size_t msg_size)
{
    size_t eocd = 0, cd, entries;

    /* the end record is in the last 22 + 65535 bytes (after a comment) */
    for (size_t i = n >= 22 ? n - 22 + 1 : 0; i-- > 0 && n - i <= 22 + 0xFFFF;)
        if (rd(z + i, 4) == 0x06054b50) {
            eocd = i + 1;
            break;
        }
    if (!eocd) {
        snprintf(msg, msg_size, "Not a zip file");
        return false;
    }
    eocd--;
    entries = rd(z + eocd + 10, 2);
    cd = rd(z + eocd + 16, 4);
    for (size_t k = 0; k < entries && cd + 46 <= n && rd(z + cd, 4) == 0x02014b50; k++) {
        size_t nlen = rd(z + cd + 28, 2), next = cd + 46 + nlen + rd(z + cd + 30, 2) + rd(z + cd + 32, 2);
        size_t loc = rd(z + cd + 42, 4), data;
        const char *fn = (const char *)z + cd + 46;

        if (cd + 46 + nlen > n || !(ends_with(fn, nlen, ".tzx") || ends_with(fn, nlen, ".tap") ||
                                    ends_with(fn, nlen, ".z80") || ends_with(fn, nlen, ".sna"))) {
            cd = next;
            continue;
        }
        snprintf(name, name_size, "%.*s", (int)nlen, fn);
        e->method = rd(z + cd + 10, 2);
        e->crc = rd(z + cd + 16, 4);
        e->csize = rd(z + cd + 20, 4);
        e->usize = rd(z + cd + 24, 4);
        if (loc + 30 > n || rd(z + loc, 4) != 0x04034b50) {
            snprintf(msg, msg_size, "Bad zip file");
            return false;
        }
        data = loc + 30 + rd(z + loc + 26, 2) + rd(z + loc + 28, 2);
        if (data + e->csize > n || (e->method != 0 && e->method != 8)) {
            snprintf(msg, msg_size, e->method > 8 ? "Zip method %u" : "Bad zip file", e->method);
            return false;
        }
        e->data = z + data;
        return true;
    }
    snprintf(msg, msg_size, "No tape or snapshot in the zip");
    return false;
}

/* Inflate (or copy) an entry into the tape half of the partition, through a
 * 32 KB window in RAM (win: the fetch buffer, free once the download is in
 * flash; a 32 KB block from the heap isn't always there): deflate looks
 * back at most that far, and each piece goes to flash as it comes. */
static bool unzip_to_flash(const zip_entry_t *e, flash_out_t *o, uint8_t *win, char *msg,
                           size_t msg_size)
{
    tinfl_decompressor *r = malloc(sizeof *r);
    size_t in_off = 0, win_off = 0;
    uint32_t crc = 0;
    bool ok = r != NULL;

    if (!ok)
        snprintf(msg, msg_size, "Out of memory (%u KB free)",
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024));
    if (ok && e->usize > HALF) {
        ok = false;
        snprintf(msg, msg_size, "Tape too big (%u KB)", (unsigned)(e->usize / 1024));
    }
    if (ok && e->method == 0) {
        while (ok && in_off < e->csize) {   /* stored: copied through RAM */
            size_t n = e->csize - in_off < WINDOW ? e->csize - in_off : WINDOW;
            memcpy(win, e->data + in_off, n);
            crc = esp_rom_crc32_le(crc, win, n);
            ok = out_write(o, win, n) == ESP_OK;
            in_off += n;
        }
    } else if (ok) {
        tinfl_status st;
        tinfl_init(r);
        do {
            size_t in_n = e->csize - in_off, out_n = WINDOW - win_off;
            st = tinfl_decompress(r, e->data + in_off, &in_n, win, win + win_off, &out_n, 0);
            in_off += in_n;
            crc = esp_rom_crc32_le(crc, win + win_off, out_n);
            if (out_n && out_write(o, win + win_off, out_n) != ESP_OK)
                ok = false;
            win_off = (win_off + out_n) & (WINDOW - 1);
        } while (ok && st == TINFL_STATUS_HAS_MORE_OUTPUT);
        ok = ok && st == TINFL_STATUS_DONE;
    }
    free(r);
    if (ok && (o->len != e->usize || crc != e->crc))
        ok = false;
    if (!ok && !msg[0])
        snprintf(msg, msg_size, "Bad zip file");
    return ok;
}

/* Without the partition: the download in the fetch buffer, the tape on the
 * heap. Returns the tape or NULL (msg set). */
static uint8_t *unzip_to_ram(const zip_entry_t *e, char *msg, size_t msg_size)
{
    uint8_t *out = e->usize ? malloc(e->usize) : NULL;
    tinfl_decompressor *r;
    bool ok;

    if (!out) {
        snprintf(msg, msg_size, "Tape too big (%u KB, %u free)", (unsigned)(e->usize / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024));
        return NULL;
    }
    if (e->method == 0) {
        ok = e->csize == e->usize;
        if (ok)
            memcpy(out, e->data, e->usize);
    } else {
        size_t in_n = e->csize, out_n = e->usize;
        r = malloc(sizeof *r);
        ok = r != NULL;
        if (ok) {
            tinfl_init(r);
            ok = tinfl_decompress(r, e->data, &in_n, out, out, &out_n,
                                  TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE &&
                 out_n == e->usize;
        }
        free(r);
    }
    if (!ok || esp_rom_crc32_le(0, out, e->usize) != e->crc) {
        free(out);
        snprintf(msg, msg_size, "Bad zip file");
        return NULL;
    }
    return out;
}

/* ---- Snapshots (Z5) ---------------------------------------------------- */

static bool snap_put_flash(void *arg, size_t off, const uint8_t *d, size_t n)
{
    (void)arg;
    return off + n <= SNAP_RAM && esp_partition_write(s_part, SNAP_IMG + off, d, n) == ESP_OK;
}

/* The file f (mapped) holds a snapshot: read it into the RAM image, plan
 * where the stub runs, reply `tape` with format 3. */
static void load_snap(const uint8_t *f, size_t len, const char *name)
{
    const size_t pkg_len = (size_t)(snapstub_end - snapstub_start);
    uint16_t e_len = snap_stub_len(snapstub_start, pkg_len);
    bool sna = ends_with(name, strlen(name), ".sna");
    char msg[48];
    uint8_t d[6 + 32];
    const void *ram;
    uint64_t t = 0;
    unsigned blocks = 0;
    size_t nl;

    if (!s_part || len > SNAP_IMG - HALF) {
        unmap();
        link_send_error_code(ERR_SNAP, !s_part ? "Snapshots need the tapes partition"
                                               : "Not a 48K snapshot");
        return;
    }
    if (esp_partition_erase_range(s_part, SNAP_IMG, SNAP_RAM) != ESP_OK) {
        unmap();
        link_send_error_code(ERR_SNAP, "Can't store the snapshot");
        return;
    }
    if (!snap_read(f, len, sna, &s_snap.regs, snap_put_flash, NULL, msg, sizeof msg)) {
        unmap();
        link_send_error_code(ERR_SNAP, msg);
        return;
    }
    unmap();                                /* the file's map goes */
    if (esp_partition_mmap(s_part, SNAP_IMG, SNAP_RAM, ESP_PARTITION_MMAP_DATA, &ram,
                           &s_snap.map) != ESP_OK) {
        link_send_error_code(ERR_SNAP, "Can't read the tape store");
        return;
    }
    s_snap.mapped = true;
    if (!e_len || !snap_plan(ram, &s_snap.regs, e_len, &s_snap.plan, msg, sizeof msg)) {
        snap_drop();
        link_send_error_code(ERR_SNAP, e_len ? msg : "Bad loader stub");
        return;
    }
    s_snap.stub_len = snap_stub(snapstub_start, pkg_len, &s_snap.regs, &s_snap.plan, s_snap.stub,
                                sizeof s_snap.stub);
    snap_img_init(&s_snap.img, ram, &s_snap.regs, &s_snap.plan);
    {   /* how long the blocks play */
        const tape_timing_t *tm = link_fast_timing();
        for (int b = 0; b < 2; b++) {
            size_t n = snap_img_block(&s_snap.img, b);
            if (!n)
                continue;
            blocks++;
            t += (uint64_t)tm->pilot_data * tm->pilot + tm->sync1 + tm->sync2;
            for (size_t i = 0; i < n; i++) {
                unsigned ones = (unsigned)__builtin_popcount(snap_img_get(&s_snap.img, i));
                t += 2ull * (ones * tm->one + (8 - ones) * tm->zero);
            }
        }
    }
    s_snap.ready = s_snap.stub_len > 0;
    ESP_LOGI(TAG, "%s: snapshot, PC %04X SP %04X, stub at %04X (%u, %02X), tail %04X", name,
             s_snap.regs.pc, s_snap.regs.sp, s_snap.plan.e_start, s_snap.plan.e_len,
             s_snap.plan.e_val, s_snap.plan.t_start);
    t = t / 3500000 + 1;
    d[0] = 3;
    d[1] = (uint8_t)blocks;
    d[2] = 0;
    d[3] = (uint8_t)t;
    d[4] = (uint8_t)(t >> 8);
    d[5] = 0;
    nl = strlen(name) < 32 ? strlen(name) : 32;
    for (size_t i = 0; i < nl; i++)
        d[6 + i] = name[i] >= 32 && name[i] < 127 ? name[i] : '?';
    link_send(RESP_TAPE, d, 6 + nl, 200);
}

/* M: the memory blocks, one after the other. */
static bool snap_pulse(void *arg, tape_pulse_t *p)
{
    (void)arg;
    for (;;) {
        if (s_snap.enc_on && tape_enc_next(&s_snap.enc, p))
            return true;
        s_snap.enc_on = false;
        if (s_snap.block >= 2)
            return false;
        {
            size_t n = snap_img_block(&s_snap.img, s_snap.block++);
            if (n) {
                tape_enc_init_get(&s_snap.enc, link_fast_timing(), snap_img_get, &s_snap.img, n);
                s_snap.enc_on = true;
            }
        }
    }
}

static void load(const char *url)
{
    size_t cap, len = 0, nl;
    uint8_t *buf = fetch_buffer(&cap), d[6 + 32];
    const uint8_t *img = NULL, *dl;
    flash_out_t out_dl = { 0, 0, 0 }, out_tape = { HALF, 0, 0 };
    fetch_opts_t opts = { 0 };
    fetch_result_t res;
    zip_entry_t e;
    tzx_info_t info = { 0 };
    char msg[48] = "", name[64];
    const char *slash;

    unmap();                                /* the old tape goes */
    svc_tape_scratch_done();                /* the download half is rewritten */
    if (!s_part)
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PART_SUBTYPE, "tapes");
    if (s_part) {
        opts.sink = dl_sink;
        opts.sink_arg = &out_dl;
        opts.sink_cap = HALF;
    }
    ESP_LOGI(TAG, "L %s (%s; heap: %u free, largest block %u)", url,
             s_part ? "into flash" : "no tapes partition: into RAM",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (fetch_get(url, &opts, buf, cap, &res, msg, sizeof msg) != ESP_OK || res.err) {
        link_send_error_code(res.err ? (uint8_t)res.err : 3, msg);
        return;
    }
    if (res.status < 200 || res.status > 299) {
        snprintf(msg, sizeof msg, "Server says HTTP %d", res.status);
        link_send_error_http(ERR_NOT_TAPE, msg, (uint16_t)res.status);
        return;
    }
    if (res.truncated) {
        link_send_error_code(ERR_TOO_BIG, s_part ? "File too big (over 512 KB)"
                                                 : "File too big (over 32 KB)");
        return;
    }
    slash = strrchr(res.url, '/');
    snprintf(name, sizeof name, "%s", slash ? slash + 1 : res.url);
    dl = s_part ? map(0, res.len) : buf;
    if (!dl) {
        link_send_error_code(ERR_TOO_BIG, "Can't read the tape store");
        return;
    }
    if (res.len >= 4 && rd(dl, 4) == 0x04034b50) {
        if (!zip_find(dl, res.len, &e, name, sizeof name, msg, sizeof msg)) {
            unmap();
            link_send_error_code(ERR_NOT_TAPE, msg);
            return;
        }
        if (s_part) {
            if (cap < WINDOW)
                snprintf(msg, sizeof msg, "Out of memory");   /* (never: 32 KB) */
            if (cap < WINDOW || !unzip_to_flash(&e, &out_tape, buf, msg, sizeof msg)) {
                unmap();
                link_send_error_code(strstr(msg, "big") || strstr(msg, "memory") ? ERR_TOO_BIG
                                                                                 : ERR_NOT_TAPE, msg);
                return;
            }
            len = out_tape.len;
            img = map(HALF, len);           /* (unmaps the download) */
        } else {
            s_tape.ram = unzip_to_ram(&e, msg, sizeof msg);
            if (!s_tape.ram) {
                link_send_error_code(strstr(msg, "big") ? ERR_TOO_BIG : ERR_NOT_TAPE, msg);
                return;
            }
            len = e.usize;
            img = s_tape.ram;
        }
    } else if (s_part) {                    /* a .tzx or .tap: into the tape half too, */
        for (size_t off = 0; off < res.len; off += cap) {   /* so the download half */
            size_t n = res.len - off < cap ? res.len - off : cap;   /* stays scratch */
            memcpy(buf, dl + off, n);       /* (through RAM: no flash read */
            if (out_write(&out_tape, buf, n) != ESP_OK) {   /*  while writing) */
                unmap();
                link_send_error_code(ERR_TOO_BIG, "Can't store the tape");
                return;
            }
        }
        len = out_tape.len;
        img = map(HALF, len);
    } else {
        len = res.len;
        s_tape.ram = malloc(len ? len : 1);
        if (!s_tape.ram) {
            snprintf(msg, sizeof msg, "Tape too big (%u KB)", (unsigned)(len / 1024));
            link_send_error_code(ERR_TOO_BIG, msg);
            return;
        }
        memcpy(s_tape.ram, buf, len);
        img = s_tape.ram;
    }
    if (img && (ends_with(name, strlen(name), ".z80") || ends_with(name, strlen(name), ".sna"))) {
        load_snap(img, len, name);
        return;
    }
    if (!img || tzx_scan(img, len, &info) != TZX_END || !info.blocks) {
        unmap();
        if (!img)
            snprintf(msg, sizeof msg, "Can't read the tape store");
        else if (!info.blocks && !info.bad_block)
            snprintf(msg, sizeof msg, "Not a tape");
        else if (info.bad_id)
            snprintf(msg, sizeof msg, "TZX block %02X not supported", info.bad_id);
        else
            snprintf(msg, sizeof msg, "Tape is damaged (block %u)", (unsigned)info.bad_block);
        link_send_error_code(img && info.bad_id ? ERR_BLOCK : ERR_NOT_TAPE, msg);
        return;
    }
    s_tape.data = img;
    s_tape.len = len;
    ESP_LOGI(TAG, "%s: %s, %u bytes, %u blocks, %u s, %u stops", name, info.tzx ? "tzx" : "tap",
             (unsigned)len, (unsigned)info.blocks, (unsigned)info.seconds, (unsigned)info.stops);
    d[0] = info.tzx ? 2 : 1;
    d[1] = (uint8_t)info.blocks;
    d[2] = (uint8_t)(info.blocks >> 8);
    d[3] = (uint8_t)info.seconds;
    d[4] = (uint8_t)(info.seconds >> 8);
    d[5] = (uint8_t)(info.stops > 255 ? 255 : info.stops);
    nl = strlen(name) < 32 ? strlen(name) : 32;
    for (size_t i = 0; i < nl; i++)         /* the Spectrum shows ASCII only */
        d[6 + i] = name[i] >= 32 && name[i] < 127 ? name[i] : '?';
    link_send(RESP_TAPE, d, 6 + nl, (uint16_t)res.status);
}

/* Scratch: an API reply into the download half (the zxdb service), read
 * through its own map while the tape stays where it is. */
static esp_partition_mmap_handle_t s_scratch_map;
static bool s_scratch_mapped;

const char *svc_tape_scratch_fetch(const char *url, size_t *len, int *status, char *msg,
                                   size_t msg_size)
{
    size_t cap;
    uint8_t *buf = fetch_buffer(&cap);
    flash_out_t out = { 0, 0, 0 };
    fetch_opts_t opts = { 0 };
    fetch_result_t res;
    const void *p;

    svc_tape_scratch_done();
    if (!s_part)
        s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PART_SUBTYPE, "tapes");
    if (s_part) {
        opts.sink = dl_sink;
        opts.sink_arg = &out;
        opts.sink_cap = HALF;
    }
    opts.accept = "application/json";
    if (fetch_get(url, &opts, buf, cap, &res, msg, msg_size) != ESP_OK || res.err)
        return NULL;
    *status = res.status;
    *len = res.len;
    if (!s_part)                            /* the fetch buffer (maybe cut) */
        return (const char *)buf;
    if (esp_partition_mmap(s_part, 0, res.len ? res.len : 1, ESP_PARTITION_MMAP_DATA, &p,
                           &s_scratch_map) != ESP_OK) {
        snprintf(msg, msg_size, "Can't read the store");
        return NULL;
    }
    s_scratch_mapped = true;
    return p;
}

void svc_tape_scratch_done(void)
{
    if (s_scratch_mapped)
        esp_partition_munmap(s_scratch_map);
    s_scratch_mapped = false;
}

static bool next_pulse(void *arg, tape_pulse_t *p)
{
    int r = tzx_next(arg, p);

    if (r == TZX_STOP)
        s_tape.paused = true;
    return r == TZX_PULSE;
}

static void play(void)
{
    s_tape.paused = false;
    ESP_ERROR_CHECK(tapeio_tx_stream(next_pulse, &s_tape.player));
    ESP_LOGI(TAG, "%s", s_tape.paused ? "stopped: PLAY goes on" : "tape done");
}

void svc_tape(uint8_t cmd, const uint8_t *args, size_t nargs)
{
    if (cmd == 'L') {
        char url[1024];
        size_t n = strnlen((const char *)args, nargs);

        if (!n || n >= sizeof url) {
            link_send_error_code(7, "Bad request");
            return;
        }
        memcpy(url, args, n);
        url[n] = 0;
        load(url);
    } else if (cmd == 'P') {
        if (!s_tape.data) {
            link_send_error_code(ERR_NO_TAPE, "No tape loaded");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(START_MS));
        tzx_init(&s_tape.player, s_tape.data, s_tape.len);
        ESP_LOGI(TAG, "P: playing");
        play();
    } else if (cmd == 'S') {
        static uint8_t d[2 + sizeof s_snap.stub];
        if (!s_snap.ready) {
            link_send_error_code(ERR_NO_TAPE, "No snapshot loaded");
            return;
        }
        d[0] = (uint8_t)s_snap.plan.e_start;
        d[1] = (uint8_t)(s_snap.plan.e_start >> 8);
        memcpy(d + 2, s_snap.stub, s_snap.stub_len);
        link_send(RESP_SNAP, d, 2 + s_snap.stub_len, 0);
    } else if (cmd == 'M') {
        if (!s_snap.ready) {                /* (the stub waits; nothing to send) */
            ESP_LOGW(TAG, "M: no snapshot");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(M_DELAY_MS));
        s_snap.block = 0;
        s_snap.enc_on = false;
        ESP_LOGI(TAG, "M: the memory");
        ESP_ERROR_CHECK(tapeio_tx_stream(snap_pulse, NULL));
    } else {
        link_send_error("Unknown request");
    }
}

bool svc_tape_paused(void)
{
    return s_tape.paused && s_tape.data;
}

void svc_tape_resume(void)
{
    if (svc_tape_paused()) {
        ESP_LOGI(TAG, "PLAY: going on");
        play();
    }
}
