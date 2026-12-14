/* turbotest - zx/lib/turbo.asm, the parameterised tape loader (M9a), in an
 * emulated Z80 fed with the modem's pulses on the EAR bit.
 *
 *   turbotest [--build DIR] [--write FILE] [--speeds 1,2,3,4]
 *
 * For each speed (the ROM's pulse lengths divided by it) it works out the
 * loader's parameters from a timing model of its code, checks the model
 * against the sample counts the loader really ends with, then measures the
 * margins: how far all pulses may stretch or shrink (a slower or faster
 * clock), and how unequal the two halves of a pulse pair may be (an EAR
 * input that switches earlier on one edge than the other), with the 48K's
 * I/O contention on every IN and a few T-states of random jitter on every
 * pulse. --write puts the speeds into an include file for the Spectrum
 * (apps/linktest/speeds.inc).
 *
 * Why the model works: the loader counts samples of 43 T-states; an edge
 * found costs a fixed number of T-states before the next sample starts, so
 * a pulse pair of D T-states ends with about (D - dead) / 43 + 2 samples.
 */
#define CHIPS_IMPL
#include "z80.h"
#include "tape.h"
#include "zxdb.h"
#include "snap.h"
#include <dirent.h>

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAME_T     69888
#define LOAD_AT     0xC000
#define BLOCK_LEN   256
#define TB_SIZE     9

static uint8_t mem[65536];
static z80_t cpu;
static uint64_t pins, T;
static unsigned wait_left, frame_phase;
static uint64_t *edges;
static size_t n_edges, edge_i;
static int level;

static uint16_t sym_main, sym_done, sym_params, sym_len, sym_result, sym_carry;
static uint16_t sym_bit_thr, sym_pilot_min, sym_at_sync;
static uint8_t harness[4096];
static size_t harness_len;

/* sample counts seen at the loader's decision points (for checking the model) */
static int rec_on, rec_bit[256], rec_pair[256], rec_sync[256];
static uint8_t cur_params[TB_SIZE];

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static uint32_t rng = 1;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

/* ---- The 48K, just enough: memory, the EAR bit, IN contention ----------- */

static int ear_now(void)
{
    while (edge_i < n_edges && edges[edge_i] <= T) {
        level ^= 1;
        edge_i++;
    }
    return level;
}

/* Extra T-states an IN to the ULA waits when the ULA is reading the screen
 * (the 48K's 6,5,4,3,2,1,0,0 pattern on the 192 screen lines). */
static unsigned contention(void)
{
    unsigned t = (unsigned)((T + frame_phase) % FRAME_T);
    static const unsigned pat[8] = { 6, 5, 4, 3, 2, 1, 0, 0 };

    if (t < 14335 || t >= 14335 + 192 * 224)
        return 0;
    t = (t - 14335) % 224;
    return t < 128 ? pat[t % 8] : 0;
}

static int with_int, space_down;
static int mic_rec, mic_level;              /* --request: MIC edges recorded */
static uint64_t mic_edges[200000];
static size_t n_mic;
static uint8_t key_rows[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };  /* 0 = down */
static const char *dump_path;

static void tick(void)
{
    static int in_io;

    if (with_int) {                         /* the ULA's 50 Hz interrupt */
        unsigned f = (unsigned)((T + frame_phase) % FRAME_T);
        if (f < 32)
            pins |= Z80_INT;
        else
            pins &= ~Z80_INT;
    }
    if (wait_left) {
        pins |= Z80_WAIT;
        wait_left--;
    } else {
        pins &= ~Z80_WAIT;
    }
    pins = z80_tick(&cpu, pins);
    T++;
    if (pins & Z80_MREQ) {
        uint16_t a = Z80_GET_ADDR(pins);
        if (pins & Z80_RD) {
            Z80_SET_DATA(pins, mem[a]);
        } else if ((pins & Z80_WR) && a >= 0x4000) {
            mem[a] = Z80_GET_DATA(pins);
        }
        in_io = 0;
    } else if (pins & Z80_IORQ) {
        if (pins & Z80_M1) {                /* interrupt acknowledge (IM 1) */
            Z80_SET_DATA(pins, 0xFF);
        } else {
            if (!in_io && !(Z80_GET_ADDR(pins) & 1))
                wait_left = contention();
            if ((pins & Z80_WR) && !(Z80_GET_ADDR(pins) & 1) && mic_rec) {
                int m = (Z80_GET_DATA(pins) >> 3) & 1;          /* MIC: bit 3 */
                if (m != mic_level && n_mic < sizeof mic_edges / sizeof mic_edges[0])
                    mic_edges[n_mic++] = T;
                mic_level = m;
            }
            if (pins & Z80_RD) {            /* EAR on bit 6; the keys; SPACE: row 7F, bit 0 */
                uint16_t a = Z80_GET_ADDR(pins);
                uint8_t v = 0xBF | (ear_now() << 6);
                if (space_down && !(a & 0x8000))
                    v &= 0xFE;
                for (int r = 0; r < 8; r++)
                    if (!(a & (0x100 << r)))
                        v &= key_rows[r] | 0xE0;
                Z80_SET_DATA(pins, v);
            }
        }
        in_io = 1;
    } else {
        in_io = 0;
    }
}

static uint16_t (*step_hook)(uint16_t pc);  /* --zxdb: the modem answers */

static uint16_t step(void)
{
    uint16_t pc;

    do
        tick();
    while (!z80_opdone(&cpu));
    pc = Z80_GET_ADDR(pins);
    return step_hook ? step_hook(pc) : pc;
}

/* ---- The harness (host/turbo/harness.asm) -------------------------------- */

static uint16_t sym(const char *path, const char *name)
{
    char line[256], want[80];
    FILE *f = fopen(path, "r");
    unsigned v;

    if (!f)
        die("no %s", path);
    snprintf(want, sizeof want, "%s:", name);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, want, strlen(want)) &&
            sscanf(line + strlen(want), " EQU 0x%x", &v) == 1) {
            fclose(f);
            return (uint16_t)v;
        }
    die("no %s in %s", name, path);
    return 0;
}

static void load_harness(const char *dir)
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/turbo_harness.bin", dir);
    if (!(f = fopen(path, "rb")))
        die("no %s", path);
    harness_len = fread(harness, 1, sizeof harness, f);
    fclose(f);
    snprintf(path, sizeof path, "%s/turbo_harness.sym", dir);
    sym_main = sym(path, "h_main");
    sym_done = sym(path, "h_done");
    sym_params = sym(path, "h_params");
    sym_len = sym(path, "h_len");
    sym_result = sym(path, "h_result");
    sym_carry = sym(path, "h_carry");
    sym_bit_thr = sym(path, "tb_p_bit_thr");
    sym_pilot_min = sym(path, "tb_p_pilot_min");
    sym_at_sync = sym(path, "tb_at_sync");
}

/* ---- Pulses ------------------------------------------------------------ */

typedef struct {
    double stretch;     /* every pulse times this */
    int skew;           /* odd pulses + skew, even ones - skew (T-states) */
    int jitter;         /* each pulse +- up to this, at random */
} distort_t;

static void make_edges(uint64_t from, const tape_timing_t *tm, const uint8_t *blk,
                       size_t len, const distort_t *d)
{
    static uint64_t buf[400000];
    tape_enc_t e;
    tape_pulse_t p;
    uint64_t t = from + 2000 + rnd() % 3000;   /* the loader is waiting already */
    size_t k = 0;

    tape_enc_init(&e, tm, blk, len);
    while (tape_enc_next(&e, &p) && k < sizeof buf / sizeof buf[0]) {
        double dur = p.tstates * d->stretch + ((k & 1) ? d->skew : -d->skew);
        if (d->jitter)
            dur += (int)(rnd() % (2 * d->jitter + 1)) - d->jitter;
        buf[k++] = t;
        if (p.pause)
            break;
        t += (uint64_t)(dur < 1 ? 1 : dur);
    }
    edges = buf;
    n_edges = k;
    edge_i = 0;
}

/* One load: 1 = the block arrived right. */
static int load(const uint8_t *params, const tape_timing_t *tm, const distort_t *d)
{
    uint8_t payload[BLOCK_LEN], blk[BLOCK_LEN + 2];
    size_t i;
    uint64_t end;
    uint16_t pc;

    for (i = 0; i < BLOCK_LEN; i++)          /* long runs of 0 and 1 bits, then noise */
        payload[i] = i < 16 ? 0x00 : i < 32 ? 0xFF : i < 48 ? 0x55 : (uint8_t)rnd();
    tape_make_block(0x91, payload, BLOCK_LEN, blk, sizeof blk);
    make_edges(0, tm, blk, sizeof blk, d);

    memset(mem, 0, sizeof mem);
    memcpy(mem + 0x8000, harness, harness_len);
    memcpy(mem + sym_params, params, TB_SIZE);
    memcpy(cur_params, params, TB_SIZE);
    mem[sym_len] = BLOCK_LEN & 0xFF;
    mem[sym_len + 1] = BLOCK_LEN >> 8;
    mem[23624] = 0x38;
    level = 0;
    edge_i = 0;
    T = 0;
    wait_left = 0;
    frame_phase = rnd() % FRAME_T;
    pins = z80_init(&cpu);
    cpu.sp = 0xFF00;
    pins = z80_prefetch(&cpu, sym_main);
    pc = step();
    end = edges[n_edges - 1] + 200000;
    while (pc != sym_done && T < end) {
        if (rec_on) {
            if (pc == sym_bit_thr)
                rec_bit[(uint8_t)(cpu.b - cur_params[6])]++;
            else if (pc == sym_pilot_min)
                rec_pair[(uint8_t)(cpu.b - cur_params[1])]++;
            else if (pc == sym_at_sync)
                rec_sync[(uint8_t)(cpu.b - cur_params[4])]++;
        }
        pc = step();
    }
    return pc == sym_done && mem[sym_carry] && !memcmp(mem + LOAD_AT, payload, BLOCK_LEN);
}

/* ---- Parameters from the timing model ---------------------------------- */

/* T-states from an edge found to the first sample for the next one (DELAY
 * n: the delay loop takes 16n + 6). Counted from the code in turbo.asm. */
#define DEAD_BIT    (265 + 32 * (n))    /* a data bit: two edges, bits loop */
#define DEAD_PAIR   (277 + 32 * (n))    /* a pilot pair */
#define DEAD_ONE    (142 + 16 * (n))    /* one edge, sync loop */
#define BYTE_EXTRA  108                 /* a byte's work after its 8th bit */

static double count2(double d, int dead) { double c = (d - dead) / 43 + 2; return c < 2 ? 2 : c; }
static double count1(double d, int dead) { double c = (d - dead) / 43 + 1; return c < 1 ? 1 : c; }

static int clamp8(double v) { int i = (int)lround(v); return i < 1 ? 1 : i > 255 ? 255 : i; }

static void make_params(const tape_timing_t *tm, uint8_t *p)
{
    const int n = 1;                    /* the shortest delay: finest timing */
    const int pairs = 32;
    double c0 = count2(2.0 * tm->zero, DEAD_BIT);
    double c1 = count2(2.0 * tm->one, DEAD_BIT);
    double cp = count2(2.0 * tm->pilot, DEAD_PAIR);
    double ch = count1(tm->pilot, DEAD_ONE);
    double cs = count1(tm->sync1, DEAD_ONE);
    int w_bit = clamp8(2 * c1 + 4), w_pair = clamp8(1.5 * cp + 4), w_sync = clamp8(1.6 * ch + 4);

    p[0] = (uint8_t)n;
    p[1] = (uint8_t)(256 - w_pair);
    p[2] = (uint8_t)(p[1] + clamp8(0.64 * cp));         /* as the ROM: 64% of a pair */
    p[3] = (uint8_t)(256 - pairs);
    p[4] = (uint8_t)(256 - w_sync);
    p[5] = (uint8_t)(p[4] + clamp8((cs + ch) / 2));
    p[6] = (uint8_t)(256 - w_bit);
    p[7] = (uint8_t)(p[6] + (int)lround(BYTE_EXTRA / 43.0));
    p[8] = (uint8_t)(p[6] + (int)lround((c0 + c1) / 2));
}

static void scaled(double s, tape_timing_t *tm)
{
    tm->pilot = (uint16_t)lround(2168 / s);
    tm->sync1 = (uint16_t)lround(667 / s);
    tm->sync2 = (uint16_t)lround(735 / s);
    tm->zero = (uint16_t)lround(855 / s);
    tm->one = (uint16_t)lround(1710 / s);
    tm->pilot_header = tm->pilot_data = 256;
    tm->pause_ms = 0;
}

/* Fraction of `tries` loads that work. */
static int works(const uint8_t *p, const tape_timing_t *tm, const distort_t *d, int tries)
{
    for (int i = 0; i < tries; i++)
        if (!load(p, tm, d))
            return 0;
    return 1;
}

/* ---- The whole app: ROM, menu, apps/linktest, the modem played here ---- */

#define API_LINK_REQUEST 32823

/* The modem's test pattern (esp32/main/link.c test_pattern). */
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

static long read_file(const char *path, uint8_t *buf, long cap)
{
    FILE *f = fopen(path, "rb");
    long n;

    if (!f)
        return -1;
    n = (long)fread(buf, 1, (size_t)cap, f);
    fclose(f);
    return n;
}

static void load_tap_code(const char *path)
{
    static uint8_t tap[65536];
    long n = read_file(path, tap, sizeof tap), off = 0;
    uint16_t start = 0;
    int code_next = 0;

    if (n < 0)
        die("no %s", path);
    while (off + 2 <= n) {
        long len = tap[off] | (tap[off + 1] << 8);
        uint8_t *b = tap + off + 2;
        if (len >= 19 && b[0] == 0 && b[1] == 3) {
            start = (uint16_t)(b[14] | (b[15] << 8));
            code_next = 1;
        } else if (code_next && b[0] == 0xFF) {
            memcpy(mem + start, b + 1, (size_t)(len - 2));
            code_next = 0;
        }
        off += 2 + len;
    }
    if (!start)
        die("no code block in %s", path);
}

static uint16_t pop16(void)
{
    uint16_t v = (uint16_t)(mem[cpu.sp] | (mem[(uint16_t)(cpu.sp + 1)] << 8));
    cpu.sp += 2;
    return v;
}

/* Runs the app for `rounds` rounds, answering each system T as the modem
 * does (pulses distorted by d), then holds SPACE and checks it stops.
 * Prints each speed's OK and BAD counts; 1 = every block arrived right. */
static int run_app(const char *dir, const char *rom, int rounds, const distort_t *d)
{
    static uint8_t payload[8192], blk[8194];
    char path[600];
    uint16_t pc, sym_round, sym_counts, sym_speeds_n;
    uint64_t limit;
    int requests = 0, ok = 1, n_spd;

    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    while (T < 150ull * FRAME_T)            /* boot the ROM: its system variables */
        tick();
    snprintf(path, sizeof path, "%s/zxmenu.tap", dir);
    load_tap_code(path);
    snprintf(path, sizeof path, "%s/linktest.bin", dir);
    if (read_file(path, mem + 0xA000, 0xFF58 - 0xA000) <= 0)
        die("no %s", path);
    snprintf(path, sizeof path, "%s/linktest.sym", dir);
    sym_round = sym(path, "round");
    sym_counts = sym(path, "counts");
    sym_speeds_n = sym(path, "SPEEDS_N");
    n_spd = sym_speeds_n;
    mem[0xFFF0] = 0x18;                     /* the app returns here: JR $ */
    mem[0xFFF1] = 0xFE;
    cpu.sp = 0x7F00;
    cpu.sp -= 2;
    mem[cpu.sp] = 0xF0;
    mem[cpu.sp + 1] = 0xFF;
    pins = z80_prefetch(&cpu, 0xA000);
    pc = step();
    limit = T + 3500000ull * 60 * rounds;
    while (mem[sym_round] <= rounds && T < limit) {
        if (pc == API_LINK_REQUEST) {       /* the modem hears the request */
            uint16_t hl = cpu.hl, bc = cpu.bc;
            const uint8_t *r = mem + hl;
            requests++;
            if (bc >= 17 && r[0] == 0 && r[1] == 'T') {
                tape_timing_t tm;
                size_t len = r[14] | r[15] << 8;
                tm.zero = r[2] | r[3] << 8;
                tm.one = r[4] | r[5] << 8;
                tm.pilot = r[6] | r[7] << 8;
                tm.sync1 = r[8] | r[9] << 8;
                tm.sync2 = r[10] | r[11] << 8;
                tm.pilot_header = tm.pilot_data = r[12] | r[13] << 8;
                tm.pause_ms = 0;
                if (len > sizeof payload)
                    die("T asks for %u bytes", (unsigned)len);
                test_pattern(payload, len, r[16]);
                len = tape_make_block(0x91, payload, len, blk, sizeof blk);
                /* the modem answers ~10 ms after the request ends */
                make_edges(T + 35000, &tm, blk, len, d);
            }
            pins = z80_prefetch(&cpu, pop16());   /* return from link_request */
        }
        pc = step();
    }
    printf("app: %d requests, %d round(s)%s\n", requests, mem[sym_round] - 1,
           T >= limit ? ", TIMED OUT" : "");
    if (T >= limit)
        ok = 0;
    for (int i = 0; i < n_spd; i++) {
        unsigned good = mem[sym_counts + 4 * i] | mem[sym_counts + 4 * i + 1] << 8;
        unsigned bad = mem[sym_counts + 4 * i + 2] | mem[sym_counts + 4 * i + 3] << 8;
        printf("  speed %d: %u ok, %u bad\n", i + 1, good, bad);
        if (bad || good < (unsigned)rounds)
            ok = 0;
    }
    if (dump_path) {                        /* the screen, for a look */
        FILE *f = fopen(dump_path, "wb");
        if (f) {
            fwrite(mem + 0x4000, 1, 6912, f);
            fclose(f);
        }
    }
    /* SPACE: the app stops and waits for a key, then returns to the menu */
    space_down = 1;
    limit = T + 3500000ull * 10;
    while (pc != 0xFFF0 && T < limit) {
        if (pc == API_LINK_REQUEST)
            pins = z80_prefetch(&cpu, pop16());
        if (T > limit - 3500000ull * 5)
            space_down = (T / 350000) & 1;  /* then press and release keys */
        pc = step();
    }
    printf("  SPACE: %s\n", pc == 0xFFF0 ? "stopped, back to the menu" : "DIDN'T STOP");
    if (pc != 0xFFF0)
        ok = 0;
    with_int = 0;
    space_down = 0;
    return ok;
}

/* ---- A request as the menu sends it (link_request), heard by the modem's
 *      decoder (components/tape/tape_dec.c) -------------------------------- */

static int run_request(const char *dir, const char *rom)
{
    static uint8_t got[4096];
    char path[600];
    tape_dec_t dec;
    int ok = 1;
    unsigned pilot = 0, max_pilot = 0;
    const size_t n = 300;

    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    while (T < 150ull * FRAME_T)
        tick();
    snprintf(path, sizeof path, "%s/zxmenu.tap", dir);
    load_tap_code(path);
    for (size_t i = 0; i < n; i++)          /* the request: 0x00 'V', then a pattern */
        mem[0xC000 + i] = i == 0 ? 0x00 : i == 1 ? 'V' : (uint8_t)(i * 7 + 3);
    mem[0xFFF0] = 0x18;
    mem[0xFFF1] = 0xFE;
    cpu.sp = 0x7F00;
    cpu.sp -= 2;
    mem[cpu.sp] = 0xF0;
    mem[cpu.sp + 1] = 0xFF;
    cpu.hl = 0xC000;
    cpu.bc = (uint16_t)n;
    mic_rec = 1;
    mic_level = 0;
    n_mic = 0;
    {
        uint64_t start = T, limit = T + 3500000ull * 10;
        uint16_t pc;
        pins = z80_prefetch(&cpu, API_LINK_REQUEST);
        do
            pc = step();
        while (pc != 0xFFF0 && T < limit);
        mic_rec = 0;
        printf("link_request, %u bytes: %.2f s, %u MIC edges%s\n", (unsigned)n,
               (double)(T - start) / 3500000, (unsigned)n_mic, pc == 0xFFF0 ? "" : ", DIDN'T RETURN");
        if (pc != 0xFFF0)
            ok = 0;
    }
    tape_dec_init(&dec, got, sizeof got);
    for (size_t i = 1; i < n_mic; i++) {
        uint32_t d = (uint32_t)(mic_edges[i] - mic_edges[i - 1]);
        tape_dec_event_t ev;
        if (d >= 1700 && d <= 2700)
            pilot++;
        else if (pilot) {
            if (pilot > max_pilot)
                max_pilot = pilot;
            pilot = 0;
        }
        ev = tape_dec_feed(&dec, d);
        if (ev != TAPE_DEC_NONE)
            printf("  decoder: event %d at edge %u\n", ev, (unsigned)i);
    }
    {
        tape_dec_event_t ev = tape_dec_end(&dec);
        int good = ev == TAPE_DEC_BLOCK_OK && dec.len == n + 2 && got[0] == 0x80 &&
                   !memcmp(got + 1, mem + 0xC000, n);
        printf("  pilot pulses: %u (the decoder needs 64)\n", max_pilot);
        printf("  modem's decoder: %s (%u bytes, flag %02X)\n", good ? "block OK, every byte right"
               : "FAILED", (unsigned)dec.len, got[0]);
        ok &= good;
    }
    with_int = 0;
    return ok;
}

/* ---- The menu's link_receive with fast replies (M9b) ----------------- */

/* The modem's timings (esp32/main/link.c): ROM replies, fast replies. */
static const tape_timing_t rom_reply = { 2168, 667, 735, 855, 1710, 3223, 3223, 200 };
static const tape_timing_t fast_reply = { 542, 167, 184, 214, 428, 256, 256, 50 };

static uint64_t edge_buf[8000000];      /* a 350 KB multi-load tape */

/* Append one block's edges from time t; returns when its pause ends. */
static uint64_t append_block(uint64_t t, const tape_timing_t *tm, const uint8_t *blk, size_t len,
                             const distort_t *d)
{
    tape_enc_t e;
    tape_pulse_t p;

    tape_enc_init(&e, tm, blk, len);
    while (tape_enc_next(&e, &p) && n_edges < sizeof edge_buf / sizeof edge_buf[0]) {
        double dur = p.tstates * d->stretch;
        if (d->jitter)
            dur += (int)(rnd() % (2 * d->jitter + 1)) - d->jitter;
        edge_buf[n_edges++] = t;
        if (p.pause)
            return t + (uint64_t)tm->pause_ms * 3500;
        t += (uint64_t)(dur < 1 ? 1 : dur);
    }
    return t;
}

/* A reply as the modem sends it: a 10-byte header block, a data block.
 * damage: 1 = the header's checksum wrong, 2 = the data's. */
static void send_reply(uint64_t t, const tape_timing_t *tm, const uint8_t *data, size_t len,
                       int damage, const distort_t *d)
{
    static uint8_t blk[8200];
    uint8_t hdr[10] = { 0, 1, (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)len,
                        (uint8_t)(len >> 8), 0, 1, 200, 0 }, hblk[12];

    edges = edge_buf;
    n_edges = edge_i = 0;
    tape_make_block(0x90, hdr, sizeof hdr, hblk, sizeof hblk);
    if (damage == 1)
        hblk[5] ^= 0x10;
    t = append_block(t, tm, hblk, sizeof hblk, d);
    tape_make_block(0x91, data, len, blk, sizeof blk);
    if (damage == 2)
        blk[len / 2] ^= 0x01;
    append_block(t, tm, blk, len + 2, d);
}

/* One case: the menu asks with link_set_fast(1), link_request, link_receive;
 * the harness answers fast (damaged as told), then answers system R at ROM
 * speed. Returns 1 if the reply arrived right and the requests were the
 * ones expected. */
static int link_case(const char *name, int damage, const distort_t *d,
                     uint16_t s_set_fast, uint16_t s_request, uint16_t s_request_flag,
                     uint16_t s_receive)
{
    static uint8_t body[6000];
    uint8_t stub[64];
    size_t k = 0, len = sizeof body;
    char log[200] = "";
    uint16_t pc;
    uint64_t limit;
    int n_req = 0, good;

    for (size_t i = 0; i < len; i++)
        body[i] = (uint8_t)rnd();
    /* the stub at 0xF000: ld a,1 / call link_set_fast / ld hl,0xF100 /
     * ld bc,2 / call link_request / ld ix,0xA000 / ld de,len /
     * call link_receive / ld (0xF110),a / ld (0xF112),bc / ld a,0 / rla /
     * ld (0xF111),a / jr $ */
#define B(x) stub[k++] = (uint8_t)(x)
#define W(x) (B((x) & 0xFF), B((x) >> 8))
    B(0x3E); B(1); B(0xCD); W(s_set_fast);
    B(0x21); W(0xF100); B(0x01); W(2); B(0xCD); W(s_request);
    B(0xDD); B(0x21); W(0xA000); B(0x11); W(len); B(0xCD); W(s_receive);
    B(0x32); W(0xF110); B(0xED); B(0x43); W(0xF112);
    B(0x3E); B(0); B(0x17); B(0x32); W(0xF111);
    B(0x18); B(0xFE);
#undef B
#undef W
    memcpy(mem + 0xF000, stub, k);
    mem[0xF100] = 0x01;
    mem[0xF101] = 'G';
    memset(mem + 0xA000, 0, len);
    cpu.sp = 0x7F00;
    pins = z80_prefetch(&cpu, 0xF000);
    pc = step();
    n_edges = edge_i = 0;
    limit = T + 3500000ull * 120;
    while (pc != (uint16_t)(0xF000 + k - 2) && T < limit) {
        if (pc == s_request_flag) {         /* the modem hears a request */
            uint8_t flag = cpu.a;
            const uint8_t *r = mem + cpu.hl;
            n_req++;
            snprintf(log + strlen(log), sizeof log - strlen(log), " %02X:%c", flag, r[1]);
            if (r[0] == 0x01 && r[1] == 'G')
                send_reply(T + 35000, flag == 0x81 ? &fast_reply : &rom_reply, body, len, damage, d);
            else if (r[0] == 0x00 && r[1] == 'R')
                send_reply(T + 35000, &rom_reply, body, len, 0, d);
            pins = z80_prefetch(&cpu, pop16());
        }
        pc = step();
    }
    good = T < limit && mem[0xF111] && mem[0xF110] == 0 &&
           (size_t)(mem[0xF112] | mem[0xF113] << 8) == len && !memcmp(mem + 0xA000, body, len);
    /* expected: one fast request; after damage, then one R at ROM speed */
    good = good && n_req == (damage ? 2 : 1) &&
           !strcmp(log, damage ? " 81:G 80:R" : " 81:G");
    printf("  %-28s %s  requests:%s  %.1f s\n", name, good ? "ok  " : "FAIL", log,
           (double)T / 3500000);
    return good;
}

static int run_link(const char *dir, const char *rom)
{
    char path[600];
    uint16_t s_set_fast, s_request, s_request_flag, s_receive;
    distort_t d = { 1.0, 0, 6 };
    int ok = 1;
    static uint8_t booted[65536];

    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    while (T < 150ull * FRAME_T)
        tick();
    snprintf(path, sizeof path, "%s/zxmenu.tap", dir);
    load_tap_code(path);
    snprintf(path, sizeof path, "%s/menu.sym", dir);
    s_set_fast = sym(path, "link_set_fast");
    s_request = sym(path, "link_request");
    s_request_flag = sym(path, "link_request_flag");
    s_receive = sym(path, "link_receive");
    memcpy(booted, mem, sizeof mem);
    printf("menu link_receive, fast replies:\n");
    static const struct { const char *name; int damage; } cases[] = {
        { "fast reply", 0 },
        { "fast header damaged -> R", 1 },
        { "fast data damaged -> R", 2 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint64_t t0 = T;
        memcpy(mem, booted, sizeof mem);
        T = t0;
        ok &= link_case(cases[i].name, cases[i].damage, &d, s_set_fast, s_request,
                        s_request_flag, s_receive);
        T = 0;
    }
    with_int = 0;
    return ok;
}

/* ---- The fast start (M9c): from LOAD "" to the menu -------------------- */

/* The modem's PLAY timings (esp32/main/link.c): the fast start's loader. */
static const tape_timing_t boot_timing = { 2168, 667, 735, 855, 1710, 3223, 3223, 500 };

/* Key presses as the ROM's keyboard scan sees them: each set held 10
 * frames, then 10 frames up (so the same key twice is two presses). A set
 * is up to two keys, row * 8 + bit; -1 = none. */
static void type_keys(const int (*keys)[2], int n)
{
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < 2; j++)
            if (keys[i][j] >= 0) {          /* a shift goes down first, as by hand */
                key_rows[keys[i][j] / 8] &= (uint8_t)~(1 << (keys[i][j] % 8));
                if (j == 0 && keys[i][1] >= 0)
                    for (uint64_t end = T + 2 * FRAME_T; T < end;)
                        step();
            }
        for (uint64_t end = T + 10 * FRAME_T; T < end;)
            step();
        memset(key_rows, 0xFF, sizeof key_rows);
        for (uint64_t end = T + 10 * FRAME_T; T < end;)
            step();
    }
}

/* Boots the ROM, types LOAD "" and plays a tape from 0.5 s later: the
 * blocks of a .tap at `tm`, then (fast != NULL) the menu as a fast block,
 * damaged first if `damage` (then sent again, as PLAY would be pressed
 * again). Runs until the menu starts (PC 0x8000) and checks the menu's
 * bytes there. */
static int boot_case(const char *name, const char *rom, const char *tap_path,
                     const tape_timing_t *tm, const uint8_t *menu, size_t menu_len,
                     int fast, int damage, uint16_t s_turbo_load)
{
    static uint8_t tap[65536], blk[8200];
    static const int load_keys[][2] = {
        { 6 * 8 + 3, -1 },                  /* J: LOAD (K mode) */
        { 7 * 8 + 1, 5 * 8 + 0 },           /* SYMBOL SHIFT + P: " */
        { 7 * 8 + 1, 5 * 8 + 0 },
        { 6 * 8 + 0, -1 },                  /* ENTER */
    };
    long n = read_file(tap_path, tap, sizeof tap), off = 0;
    distort_t d = { 1.0, 0, 6 };
    uint64_t t, limit;
    uint16_t pc = 0;
    int loads = 0, prints = 0, good;

    if (n < 0)
        die("no %s", tap_path);
    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    edges = edge_buf;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    while (T < 200ull * FRAME_T)            /* the ROM's start: RAM test, (c) */
        step();
    type_keys(load_keys, 4);
    t = T + 1750000;
    while (off + 2 <= n) {                  /* the .tap, as the modem plays it */
        long len = tap[off] | (tap[off + 1] << 8);
        t = append_block(t, tm, tap + off + 2, (size_t)len, &d);
        off += 2 + len;
    }
    if (fast) {
        size_t len = tape_make_block(0xFF, menu, menu_len, blk, sizeof blk);
        if (damage) {
            blk[len / 2] ^= 0x04;
            t = append_block(t, &fast_reply, blk, len, &d);
            blk[len / 2] ^= 0x04;
            t += 3500000;                   /* PLAY again a second later */
        }
        append_block(t, &fast_reply, blk, len, &d);
    }
    limit = t + 3500000ull * 30;
    while (pc != 0x8000 && T < limit) {
        pc = step();
        if (fast && pc == s_turbo_load)
            loads++;
        if (loads && pc == 0x1601)          /* CHAN-OPEN: "Press PLAY again" */
            prints++;
    }
    good = pc == 0x8000 && !memcmp(mem + 0x8000, menu, menu_len);
    if (fast)
        good = good && loads == (damage ? 2 : 1) && prints == (damage ? 1 : 0);
    printf("  %-30s %s  menu at %.1f s", name, good ? "ok  " : "FAIL", (double)T / 3500000);
    if (fast)
        printf(", %d fast load(s), %d message(s)", loads, prints);
    printf("\n");
    with_int = 0;
    return good;
}

/* ---- A snapshot through the loader stub (zx/snap, ZXDB Loader Z5) ------- */

/* The stub, relocated and filled in as the modem does it (components/snap),
 * runs in the emulated 48K: it asks for the memory (its MIC output is the
 * request), the blocks come as the modem plays them, and when the game's
 * PC is reached the RAM and every register are checked against the
 * snapshot. damage: the first block 0 arrives with a wrong byte (the stub
 * must wait for block 1 to end, as the modem is deaf while it plays, and
 * ask again). The screen goes to --dump. */
static uint8_t snap_ram[SNAP_RAM];

static bool snap_put(void *arg, size_t off, const uint8_t *d, size_t n)
{
    (void)arg;
    if (off + n > SNAP_RAM)
        return false;
    memcpy(snap_ram + off, d, n);
    return true;
}

static int snap_flip = -1;                  /* block byte to damage, once */

static uint8_t snap_get_damaged(void *arg, size_t i)
{
    uint8_t b = snap_img_get(arg, i);
    return (int)i == snap_flip ? (uint8_t)(b ^ 0x10) : b;
}

/* The memory blocks from time t, as the modem plays them. */
static uint64_t snap_edges(uint64_t t, snap_img_t *im, int damage)  /* -> the end */
{
    edges = edge_buf;
    n_edges = edge_i = 0;
    level = 0;
    for (int b = 0; b < 2; b++) {
        size_t len = snap_img_block(im, b);
        tape_enc_t e;
        tape_pulse_t p;
        if (!len)
            continue;
        snap_flip = damage && b == 0 ? (int)len / 2 : -1;
        tape_enc_init_get(&e, &fast_reply, snap_get_damaged, im, len);
        while (tape_enc_next(&e, &p)) {
            edge_buf[n_edges++] = t;
            if (p.pause) {
                t += (uint64_t)fast_reply.pause_ms * 3500;
                break;
            }
            t += p.tstates;
        }
    }
    return t;
}

/* The modem's side of a snapshot: read, planned, the stub made (as
 * svc_tape.c does it). */
static struct {
    int ready, asks, lost, at_tail, done, damage;
    uint64_t busy;                          /* the modem plays until then */
    snap_regs_t r;
    snap_plan_t plan;
    snap_img_t im;
    uint8_t stub[1024];
    size_t stub_n;
    uint16_t s_blocks;                      /* the stub's "blocks" label */
    uint64_t start;
} zs;

/* 1 ready, 0 no plan, 2 refused (msg says why). */
static int snap_prepare(const char *dir, const char *path, char *msg, size_t msg_size)
{
    static uint8_t file[1 << 20], pkg[1024];
    char path2[600];
    long n = read_file(path, file, sizeof file);
    size_t pkg_n, plen = strlen(path);
    uint16_t e_len;
    int sna = plen > 4 && (path[plen - 1] | 0x20) == 'a';

    memset(&zs, 0, sizeof zs);
    if (n <= 0 || n == (long)sizeof file) {
        snprintf(msg, msg_size, "no file (or too big)");
        return 2;
    }
    if (!snap_read(file, (size_t)n, sna, &zs.r, snap_put, NULL, msg, msg_size))
        return 2;
    snprintf(path2, sizeof path2, "%s/snapstub.bin", dir);
    pkg_n = (size_t)read_file(path2, pkg, sizeof pkg);
    e_len = snap_stub_len(pkg, pkg_n);
    if (!e_len)
        die("bad %s", path2);
    snprintf(path2, sizeof path2, "%s/snapstub.sym", dir);
    zs.s_blocks = sym(path2, "blocks");
    if (!snap_plan(snap_ram, &zs.r, e_len, &zs.plan, msg, msg_size))
        return 0;
    zs.stub_n = snap_stub(pkg, pkg_n, &zs.r, &zs.plan, zs.stub, sizeof zs.stub);
    snap_img_init(&zs.im, snap_ram, &zs.r, &zs.plan);
    zs.ready = 1;
    return 1;
}

/* Every step while a snapshot loads: the stub's requests answered with the
 * blocks, and the game's start noticed. */
static void snap_watch(uint16_t pc)
{
    if (!zs.ready || zs.done)
        return;
    if (pc == (uint16_t)(zs.plan.e_start + zs.s_blocks) && !zs.at_tail) {
        if (!zs.asks++)
            zs.start = T;
        if (T < zs.busy) {                  /* the modem is still playing: */
            zs.lost++;                      /*   it doesn't hear the request */
            return;
        }
        /* the request is out: the modem plays the blocks ~0.2 s later, and
         * listens again 0.1 s after the end */
        zs.busy = snap_edges(T + 700000, &zs.im, zs.damage && zs.asks == 1) + 350000;
    }
    if (pc == zs.plan.t_start)
        zs.at_tail = 1;
    if (zs.at_tail && pc == zs.r.pc)
        zs.done = 1;
}

/* RAM and registers against the snapshot; 1 = all right. */
static int snap_check(void)
{
    unsigned bad = 0, first = 0;
    const snap_regs_t *r = &zs.r;
    int regs, rdiff, ok;

    for (unsigned a = 0x4000; a < 0x10000; a++) {
        if (a >= zs.plan.t_start && a < (unsigned)zs.plan.t_start + SNAP_TAIL)
            continue;                       /* below SP: the tail */
        if (mem[a] != snap_ram[a - 0x4000] && !bad++)
            first = a;
    }
    regs = cpu.af == r->af && cpu.bc == r->bc && cpu.de == r->de && cpu.hl == r->hl &&
           cpu.af2 == r->af2 && cpu.bc2 == r->bc2 && cpu.de2 == r->de2 && cpu.hl2 == r->hl2 &&
           cpu.ix == r->ix && cpu.iy == r->iy && cpu.sp == r->sp && cpu.i == r->i &&
           cpu.im == r->im && cpu.iff1 == (r->iff1 != 0);
    rdiff = ((cpu.r & 0x7F) - (r->r & 0x7F)) & 0x7F;
    ok = !bad && regs && (cpu.r & 0x80) == (r->r & 0x80) && rdiff <= 1;
    printf("%s  %.1f s, %d request(s)", ok ? "ok  " : "FAIL", (double)(T - zs.start) / 3500000,
           zs.asks);
    if (zs.lost)
        printf(" (%d unheard)", zs.lost);
    if (bad)
        printf(", %u RAM byte(s) differ (first %04X)", bad, first);
    if (!regs)
        printf(", registers: AF %04X/%04X BC %04X/%04X DE %04X/%04X HL %04X/%04X SP %04X/%04X"
               " IX %04X/%04X IY %04X/%04X I %02X/%02X IM %d/%d IFF %d/%d",
               cpu.af, r->af, cpu.bc, r->bc, cpu.de, r->de, cpu.hl, r->hl, cpu.sp, r->sp, cpu.ix,
               r->ix, cpu.iy, r->iy, cpu.i, r->i, cpu.im, r->im, cpu.iff1, r->iff1);
    if (rdiff > 1)
        printf(", R %02X/%02X", cpu.r, r->r);
    printf("\n");
    return ok;
}

static void dump_screen(void)
{
    if (dump_path) {
        FILE *f = fopen(dump_path, "wb");
        if (f) {
            fwrite(mem + 0x4000, 1, 6912, f);
            fclose(f);
        }
    }
}

static int run_snap(const char *dir, const char *rom, const char *path, int damage)
{
    char msg[64];
    int r = snap_prepare(dir, path, msg, sizeof msg), ok;
    uint64_t limit;

    if (r != 1) {
        printf("  %-40.40s %s: %s\n", path, r ? "refused" : "no plan", msg);
        return r;
    }
    zs.damage = damage;
    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    edges = edge_buf;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    while (T < 150ull * FRAME_T)            /* the ROM's start: a machine running */
        step();
    for (size_t i = 0x5C00; i < 0x10000; i++)   /* what was there: anything */
        mem[i] = (uint8_t)(i * 13 + 7);
    memcpy(mem + zs.plan.e_start, zs.stub, zs.stub_n);
    pins = z80_prefetch(&cpu, zs.plan.e_start);
    limit = T + 3500000ull * 300;
    while (T < limit && !zs.done)
        snap_watch(step());
    printf("  %-40.40s %s, E %04X+%u (%02X), tail %04X: ", path,
           (path[strlen(path) - 1] | 0x20) == 'a' ? "sna" : "z80", zs.plan.e_start, zs.plan.e_len,
           zs.plan.e_val, zs.plan.t_start);
    if (!zs.done) {
        printf("FAIL: never reached PC %04X (%d request(s), at %04X)\n", zs.r.pc, zs.asks, cpu.pc);
        return 0;
    }
    ok = snap_check();
    for (uint64_t end = T + 3500000ull * 2; T < end;)   /* the game runs a little */
        step();
    dump_screen();
    with_int = 0;
    return ok;
}

/* ---- The ZXDB Loader's screens (apps/zxdb), the modem played here ------ */

/* The app runs on the real ROM and menu; link_request and link_receive are
 * answered at once, as the modem would answer: zxdb S and E from API
 * replies saved by host/tools/zxdbtest.py (build/zxdbjson), through the
 * same record builders as the firmware (components/zxdb); tape L with a
 * made-up tape. Keys come from a script; SHOT prints the screen as text.
 *
 *   turbotest --zxdb "t:dizzy ENTER SHOT 6 ENTER SHOT ..."
 *   t:TEXT types it (_ = space), ENTER, C1 (CAPS+1), 6, 7, N, M, SHOT, a
 *   single letter or digit; the run ends at the script's end, when the app
 *   asks to play (tape P: then LOAD "" must start) or returns to the menu. */

static void type_keys(const int (*keys)[2], int n);

#define API_LINK_RECEIVE 32826
#define API_LINK_HEADER  32786

static uint8_t zx_reply[4096];
static size_t zx_reply_len;
static int zx_reply_type = -1, zx_played, zx_loading;
static uint16_t zx_status;

static void zx_error(int code, const char *text)
{
    zx_reply[0] = (uint8_t)code;
    zx_reply_len = 1 + strlen(text);
    memcpy(zx_reply + 1, text, zx_reply_len - 1);
    zx_reply_type = 1;
}

/* A file in dir whose name starts with pre and ends with end, into out. */
static int find_entry(const char *dir, const char *pre, const char *end, char *out, size_t cap)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int found = 0;

    if (!d)
        return 0;
    while (!found && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name), ne = strlen(end);
        if (!strncmp(e->d_name, pre, strlen(pre)) && n >= ne && !strcmp(e->d_name + n - ne, end)) {
            snprintf(out, cap, "%s", e->d_name);
            found = 1;
        }
    }
    closedir(d);
    return found;
}

/* The modem hears a request. */
static void zx_request(const char *dir, const uint8_t *r, size_t n)
{
    static char json[1 << 20];
    char path[700], text[80];
    long len;

    zx_status = 200;
    if (n >= 4 && r[0] == 0x06 && r[1] == 'S') {
        size_t k = 0;
        for (size_t i = 3; i < n && r[i] && k < sizeof text - 1; i++)
            text[k++] = r[i] == ' ' ? '_' : (char)r[i];
        text[k] = 0;
        printf("  > zxdb S page %u \"%s\"\n", r[2], text);
        snprintf(path, sizeof path, "%s/zxdbjson/search-%s-%u.json", dir, text, r[2]);
        len = read_file(path, (uint8_t *)json, sizeof json);
        if (len <= 0) {
            zx_error(3, "No saved reply (test)");
            return;
        }
        zx_reply_len = zxdb_search_records(json, (size_t)len, r[2], zx_reply, sizeof zx_reply);
        zx_reply_type = zx_reply_len ? 9 : 1;
        if (!zx_reply_len)
            zx_error(8, "Bad reply from ZXDB");
    } else if (n >= 5 && r[0] == 0x06 && r[1] == 'E') {
        unsigned id = r[2] | r[3] << 8 | (unsigned)r[4] << 16;
        printf("  > zxdb E %u\n", id);
        snprintf(path, sizeof path, "%s/zxdbjson/e%07u.json", dir, id);
        len = read_file(path, (uint8_t *)json, sizeof json);
        if (len <= 0) {
            zx_error(9, "Not in ZXDB");
            return;
        }
        zx_reply_len = zxdb_entry_record(json, (size_t)len, zx_reply, 3072);
        zx_reply_type = zx_reply_len ? 10 : 1;
        if (!zx_reply_len)
            zx_error(8, "Bad reply from ZXDB");
    } else if (n >= 3 && r[0] == 0x05 && r[1] == 'L') {
        const char *url = (const char *)r + 2, *name = strrchr(url, '/');
        printf("  > tape L %.*s\n", (int)strnlen(url, n - 2), url);
        name = name ? name + 1 : url;
        if (strstr(name, ".z80") || strstr(name, ".Z80") || strstr(name, ".sna") ||
            strstr(name, ".SNA")) {
            /* a snapshot: the survey's zip (build/zxdbsurvey/s<id>-NAME)
             * gives the id, build/snaps/<id>-* the file unpacked */
            char sub[700], want[200], found[300], msg[64];
            path[0] = 0;
            snprintf(sub, sizeof sub, "%s/zxdbsurvey", dir);
            snprintf(want, sizeof want, "-%.150s", name);
            if (find_entry(sub, "s", want, found, sizeof found)) {
                char idp[16];
                snprintf(idp, sizeof idp, "%.7s-", found + 1);
                snprintf(sub, sizeof sub, "%s/snaps", dir);
                if (find_entry(sub, idp, "", found, sizeof found))
                    snprintf(path, sizeof path, "%.300s/%.300s", sub, found);
            }
            if (!path[0]) {
                zx_error(3, "No saved snapshot (test)");
                return;
            }
            if (snap_prepare(dir, path, msg, sizeof msg) != 1) {
                zx_error(12, msg);
                return;
            }
            printf("  > snapshot %s: stub at %04X, tail %04X\n", path, zs.plan.e_start,
                   zs.plan.t_start);
            zx_reply[0] = 3;                /* a snapshot, 2 blocks, 1:12 */
            zx_reply[1] = 2, zx_reply[2] = 0;
            zx_reply[3] = 72, zx_reply[4] = 0;
            zx_reply[5] = 0;
            zx_reply_len = 6 + strnlen(name, 32);
            memcpy(zx_reply + 6, name, zx_reply_len - 6);
            zx_reply_type = 8;
            return;
        }
        zx_reply[0] = 2;                    /* tzx, 4 blocks, 3:49, no stops */
        zx_reply[1] = 4, zx_reply[2] = 0;
        zx_reply[3] = 229, zx_reply[4] = 0;
        zx_reply[5] = 0;
        zx_reply_len = 6 + strnlen(name, 32);
        memcpy(zx_reply + 6, name, zx_reply_len - 6);
        zx_reply_type = 8;
    } else if (n >= 2 && r[0] == 0x05 && r[1] == 'S' && zs.ready) {
        printf("  > tape S: the stub, %u bytes for %04X\n", (unsigned)zs.stub_n, zs.plan.e_start);
        zx_reply[0] = (uint8_t)zs.plan.e_start;
        zx_reply[1] = (uint8_t)(zs.plan.e_start >> 8);
        memcpy(zx_reply + 2, zs.stub, zs.stub_n);
        zx_reply_len = 2 + zs.stub_n;
        zx_reply_type = 11;
    } else if (n >= 2 && r[0] == 0x05 && r[1] == 'P') {
        printf("  > tape P\n");
        zx_played = 1;
        zx_reply_type = -1;
    } else {
        printf("  > ?? %u bytes: %02X %02X\n", (unsigned)n, r[0], n > 1 ? r[1] : 0);
        zx_error(7, "Unknown request");
    }
}

/* The screen as text: each cell against the ROM font, either way round
 * (other glyphs '#'); a '*' after a row that has a highlighted cell (a
 * paper that isn't black). */
static void zx_shot(const char *label)
{
    printf("  --- %s\n", label);
    for (int r = 0; r < 24; r++) {
        char line[33];
        int hl = 0, last = -1;
        for (int c = 0; c < 32; c++) {
            uint8_t cell[8], attr = mem[0x5800 + r * 32 + c];
            int ch = '#';
            for (int l = 0; l < 8; l++)
                cell[l] = mem[0x4000 | ((r & 0x18) << 8) | ((r & 7) << 5) | c | (l << 8)];
            for (int g = 32; g < 128 && ch == '#'; g++) {
                const uint8_t *f = mem + 0x3D00 + (g - 32) * 8;
                int same = 1, inv = 1;
                for (int l = 0; l < 8; l++) {
                    same &= cell[l] == f[l];
                    inv &= cell[l] == (uint8_t)~f[l];
                }
                if (same || inv)
                    ch = g;
            }
            line[c] = (char)ch;
            if (ch != ' ')
                last = c;
            if (attr & 0x38)
                hl = 1;
        }
        line[last + 1] = 0;
        printf("  %2d|%s%s\n", r, line, hl && r ? "   *" : "");
    }
}

static int zx_key(const char *t)
{
    static const char *rows[8] = { "\001ZXCV", "ASDFG", "QWERT", "12345", "09876", "POIUY",
                                   "\rLKJH", " \002MNB" };
    int up = toupper((unsigned char)*t);
    for (int r = 0; r < 8; r++)
        for (int b = 0; b < 5; b++)
            if (rows[r][b] == up)
                return r * 8 + b;
    return -1;
}

static const char *zx_dir;

/* Every step: link_request and link_receive answered at once. */
static uint16_t zx_hook(uint16_t pc)
{
    static int watch = -2;
    if (watch == -2)
        watch = getenv("ZX_WATCH") ? (int)strtol(getenv("ZX_WATCH"), NULL, 16) : -1;
    if (pc == watch)                        /* ZX_WATCH=hex: registers there */
        fprintf(stderr, "  @%04X %.2f s: A %02X BC %04X HL %04X LAST_K %02X FLAGS %02X MODE %02X\n",
                pc, (double)T / 3500000, cpu.a, cpu.bc, cpu.hl, mem[23560], mem[23611], mem[23617]);
    if (zx_played && pc == 0x12B4)          /* start_load reached the ROM */
        zx_loading = 1;
    snap_watch(pc);
    if (pc == API_LINK_REQUEST) {
        zx_request(zx_dir, mem + cpu.hl, cpu.bc);
        pins = z80_prefetch(&cpu, pop16());
        return cpu.pc;
    }
    if (pc == API_LINK_RECEIVE) {
        if (zx_reply_type < 0 || zx_reply_len > cpu.de) {
            cpu.a = zx_reply_type < 0 ? 2 : 3;   /* SPACE / too long */
            cpu.f &= (uint8_t)~Z80_CF;
        } else {
            uint8_t h[10] = { (uint8_t)zx_reply_type, 1, (uint8_t)zx_reply_len,
                              (uint8_t)(zx_reply_len >> 8), (uint8_t)zx_reply_len,
                              (uint8_t)(zx_reply_len >> 8), 0, 1, (uint8_t)zx_status,
                              (uint8_t)(zx_status >> 8) };
            memcpy(mem + API_LINK_HEADER, h, sizeof h);
            memcpy(mem + cpu.ix, zx_reply, zx_reply_len);
            cpu.a = (uint8_t)zx_reply_type;
            cpu.bc = (uint16_t)zx_reply_len;
            cpu.f |= Z80_CF;
        }
        zx_reply_type = -1;
        pins = z80_prefetch(&cpu, pop16());
        return cpu.pc;
    }
    return pc;
}

static int run_zxdb(const char *dir, const char *rom, const char *script)
{
    char path[600], tok[128];
    const char *s = script;
    uint16_t pc = 0;
    int ok = 1;

    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    while (T < 150ull * FRAME_T)
        tick();
    snprintf(path, sizeof path, "%s/zxmenu.tap", dir);
    load_tap_code(path);
    snprintf(path, sizeof path, "%s/zxdb.bin", dir);
    if (read_file(path, mem + 0xA000, 0xFF58 - 0xA000) <= 0)
        die("no %s", path);
    mem[0xFFF0] = 0x18;                     /* the app returns here: JR $ */
    mem[0xFFF1] = 0xFE;
    cpu.sp = 0x7F00;
    cpu.sp -= 2;
    mem[cpu.sp] = 0xF0;
    mem[cpu.sp + 1] = 0xFF;
    zx_dir = dir;
    step_hook = zx_hook;
    mem[23611] |= 0x08;                     /* FLAGS: L mode, as after RUN */
    pins = z80_prefetch(&cpu, 0xA000);

    for (;;) {
        int keys[2][2] = { { -1, -1 }, { -1, -1 } }, nk = 0, n = 0;
        uint64_t settle = T + 40 * FRAME_T;
        /* run until the app has settled (requests answered at once) */
        while (T < settle || (zs.asks && !zs.done && T < zs.start + 3500000ull * 300)) {
            pc = step();
            if (pc == 0xFFF0) {
                printf("  (back in the menu)\n");
                return ok;
            }
            if (zs.done) {
                printf("  (the snapshot's game started) ");
                ok = snap_check();
                for (uint64_t end = T + 3500000ull * 2; T < end;)
                    step();
                zx_shot("the game");
                dump_screen();
                return ok;
            }
            if (zx_loading) {
                printf("  (LOAD \"\" started by the ROM)\n");
                zx_shot("after start_load");
                return ok;
            }
        }
        if (zx_played) {
            printf("  PLAY asked, but LOAD \"\" didn't start\n");
            return 0;
        }
        while (*s == ' ')
            s++;
        if (!*s) {
            printf("  (end: PC %04X, SP %04X)\n", pc, cpu.sp);
            zx_shot("end");
            return ok;
        }
        while (*s && *s != ' ' && n < (int)sizeof tok - 1)
            tok[n++] = *s++;
        tok[n] = 0;
        if (!strcmp(tok, "SHOT")) {
            zx_shot("shot");
            continue;
        }
        if (!strncmp(tok, "t:", 2)) {
            for (const char *c = tok + 2; *c; c++) {
                static const char sym[] = "/V.M:Z-J_0";   /* SYMBOL SHIFT + key */
                const char *y = *c != '_' ? strchr(sym, *c) : NULL;
                int k[1][2] = { { *c == '_' ? 7 * 8 : zx_key(c), -1 } };
                if (y && (y - sym) % 2 == 0)
                    k[0][0] = 7 * 8 + 1, k[0][1] = zx_key(y + 1);
                if (k[0][0] < 0)
                    die("no key for '%c'", *c);
                type_keys((const int (*)[2])k, 1);
            }
            continue;
        }
        if (!strcmp(tok, "ENTER"))
            keys[0][0] = 6 * 8, nk = 1;
        else if (tok[0] == 'C' && tok[1] >= '0' && tok[1] <= '9' && !tok[2])
            keys[0][0] = 0, keys[0][1] = zx_key(tok + 1), nk = 1;   /* CAPS+n */
        else if (!tok[1] && zx_key(tok) >= 0)
            keys[0][0] = zx_key(tok), nk = 1;
        else
            die("unknown script word %s", tok);
        type_keys((const int (*)[2])keys, nk);
    }
}

/* ---- A tape image through the TZX player (the tape service, ZXDB) ------ */

/* Edges for a whole .tzx/.tap from t, as the modem plays it; at a "stop the
 * tape" point it waits 2 s (PLAY pressed again). Returns the end, or 0 if
 * the player refused the file. */
static uint64_t stop_at[64];                /* when the tape stopped */

static uint64_t tape_edges(uint64_t t, const uint8_t *img, size_t n, int *stops)
{
    tzx_t z;
    tape_pulse_t p;
    int lvl = 0, r;

    edges = edge_buf;
    n_edges = edge_i = 0;
    level = 0;
    tzx_init(&z, img, n);
    while ((r = tzx_next(&z, &p)) != TZX_END) {
        if (r == TZX_ERROR)
            return 0;
        if (r == TZX_STOP) {                /* a key for the game, then PLAY */
            if (*stops < 64)
                stop_at[*stops] = t;
            (*stops)++;
            t += 3 * 3500000ull;
            continue;
        }
        if (n_edges >= sizeof edge_buf / sizeof edge_buf[0])
            die("tape too long for the edge buffer");
        if (p.level == TAPE_LVL_TOGGLE || (p.level == TAPE_LVL_HIGH) != lvl) {
            edge_buf[n_edges++] = t;
            lvl ^= 1;
        }
        t += p.tstates ? p.tstates : 1;
    }
    return t;
}

/* LOAD "" and play a tape image into the emulated 48K, then a few seconds
 * more. Reports a ROM error ("R Tape loading error" and the like) and where
 * the program runs at the end; 1 = loaded (no error, not in the ROM's tape
 * routines at the end). The screen goes to --dump (a .scr). */
static uint16_t launch_at;                  /* --launch: the app's start_load */
static const char *launch_dir;
static int boot_to_menu(const char *dir, const char *rom);

static int run_tape(const char *path, const char *rom, double extra)
{
    static uint8_t img[1 << 20];
    static const int load_keys[][2] = {
        { 6 * 8 + 3, -1 }, { 7 * 8 + 1, 5 * 8 + 0 }, { 7 * 8 + 1, 5 * 8 + 0 }, { 6 * 8 + 0, -1 },
    };
    long n = read_file(path, img, sizeof img);
    tzx_info_t info;
    uint64_t end;
    uint16_t pc = 0;
    int stops = 0, last_report = -1, good;
    const char *tp = getenv("TT_PC");
    uint16_t trace_pc = tp ? (uint16_t)strtol(tp, NULL, 16) : 0;
    int traced = 0;
    int getenv_ppc = getenv("TT_PPC") != NULL, n_ppc = 0;

    if (n <= 0 || n == (long)sizeof img)
        die("no %s (or too big)", path);
    if (tzx_scan(img, (size_t)n, &info) != TZX_END) {
        printf("  %s: REFUSED, block %u (ID %02X)\n", path, (unsigned)info.bad_block, info.bad_id);
        return 0;
    }
    memset(mem, 0, sizeof mem);
    if (read_file(rom, mem, 16384) != 16384)
        die("no 48K ROM at %s (--rom)", rom);
    with_int = 1;
    frame_phase = 0;
    T = 0;
    edges = edge_buf;
    n_edges = edge_i = 0;
    level = 0;
    pins = z80_init(&cpu);
    if (launch_at) {
        /* as the ZXDB Loader does it: the menu runs (started by the fast
         * start's BASIC line), the app is in, and P was sent: start_load */
        char app[600];
        if (!boot_to_menu(launch_dir, rom))
            die("the fast start didn't reach the menu");
        with_int = 1;
        snprintf(app, sizeof app, "%s/zxdb.bin", launch_dir);
        if (read_file(app, mem + 0xA000, 0xFF58 - 0xA000) <= 0)
            die("no %s", app);
        pins = z80_prefetch(&cpu, launch_at);
        end = tape_edges(T + 3500000, img, (size_t)n, &stops);
    } else {
        while (T < 200ull * FRAME_T)
            step();
        type_keys(load_keys, 4);
        end = tape_edges(T + 1750000, img, (size_t)n, &stops);
    }
    end += (uint64_t)(extra * 3500000);
    while (T < end) {
        int down = 0;
        for (int i = 0; i < stops && i < 64; i++)   /* ENTER 1-1.2 s after a stop */
            if (T >= stop_at[i] + 3500000 && T < stop_at[i] + 4200000)
                down = 1;
        key_rows[6] = down ? 0xFE : 0xFF;
        pc = step();
        if (getenv_ppc) {                   /* TT_PPC: BASIC line changes */
            static unsigned last = 0x10000;
            unsigned l = mem[0x5C45] | mem[0x5C46] << 8;
            if (l != last && n_ppc < 40) {
                n_ppc++;
                fprintf(stderr, "  %.2f s line %u (NEWPPC %u NSPPC %u ERR_SP %04X)\n",
                        (double)T / 3500000, l, mem[0x5C42] | mem[0x5C43] << 8, mem[0x5C44],
                        mem[0x5C3D] | mem[0x5C3E] << 8);
                last = l;
                if (l == 0 && mem[0x5C44] == 0 && getenv("TT_DUMP")) {
                    FILE *f = fopen(getenv("TT_DUMP"), "wb");
                    if (f) {
                        fwrite(mem, 1, sizeof mem, f);
                        fclose(f);
                    }
                }
            }
        }
        if (trace_pc && pc == trace_pc && !traced++)   /* TT_PC=hex: where from */
            fprintf(stderr, "PC %04X at %.2f s: line %u statement %u, SP %04X, ERR_SP %04X\n",
                    pc, (double)T / 3500000, mem[0x5C45] | mem[0x5C46] << 8, mem[0x5C47],
                    cpu.sp, mem[0x5C3D] | mem[0x5C3E] << 8);
        if (trace_pc && pc == trace_pc && traced == 1 && getenv("TT_DUMP")) {
            FILE *f = fopen(getenv("TT_DUMP"), "wb");
            if (f) {
                fwrite(mem, 1, sizeof mem, f);
                fclose(f);
            }
            traced++;
        }
        if (pc == 0x1303) {                 /* MAIN-4: the ROM prints a report */
            last_report = mem[0x5C3A];
        }
    }
    good = last_report != 0x1A && !(pc >= 0x0556 && pc < 0x0605);
    printf("  %-44.44s %s  %s, %u blocks, %u s, %d stop(s); end PC %04X%s", path,
           good ? "ok  " : "FAIL", info.tzx ? "tzx" : "tap", (unsigned)info.blocks,
           (unsigned)info.seconds, stops, pc, pc < 0x4000 ? " (ROM)" : "");
    if (last_report >= 0)
        printf(", report %c", last_report == 0xFF ? '0' : last_report < 9 ? '1' + last_report
                                                 : 'A' + last_report - 9);
    printf("\n");
    if (dump_path) {
        FILE *f = fopen(dump_path, "wb");
        if (f) {
            fwrite(mem + 0x4000, 1, 6912, f);
            fclose(f);
        }
    }
    with_int = 0;
    return good;
}

/* The fast start up to the menu's first instruction (PC 0x8000), the
 * machine as BASIC line 20 leaves it. 1 = got there. */
static int boot_to_menu(const char *dir, const char *rom)
{
    static uint8_t menu[0x1000];
    char path[600];
    long menu_len;
    uint16_t s_turbo_load;

    snprintf(path, sizeof path, "%s/zxmenu.bin", dir);
    menu_len = read_file(path, menu, sizeof menu);
    snprintf(path, sizeof path, "%s/boot.sym", dir);
    s_turbo_load = sym(path, "turbo_load");
    snprintf(path, sizeof path, "%s/zxboot.tap", dir);
    return menu_len > 0 && boot_case("(fast start)", rom, path, &boot_timing, menu,
                                     (size_t)menu_len, 1, 0, s_turbo_load);
}

static int run_boot(const char *dir, const char *rom)
{
    static uint8_t menu[0x1000];
    char path[600], boot_tap[600], menu_tap[600];
    long menu_len;
    uint16_t s_turbo_load;
    int ok = 1;

    snprintf(path, sizeof path, "%s/zxmenu.bin", dir);
    menu_len = read_file(path, menu, sizeof menu);
    if (menu_len <= 0 || menu_len == (long)sizeof menu)
        die("no %s (or too long)", path);
    snprintf(path, sizeof path, "%s/boot.sym", dir);
    s_turbo_load = sym(path, "turbo_load");
    snprintf(boot_tap, sizeof boot_tap, "%s/zxboot.tap", dir);
    snprintf(menu_tap, sizeof menu_tap, "%s/zxmenu.tap", dir);
    printf("LOAD \"\" and PLAY, to the menu:\n");
    ok &= boot_case("fast start", rom, boot_tap, &boot_timing, menu, (size_t)menu_len, 1, 0,
                    s_turbo_load);
    ok &= boot_case("fast start, damaged -> again", rom, boot_tap, &boot_timing, menu,
                    (size_t)menu_len, 1, 1, s_turbo_load);
    ok &= boot_case("ROM speed (PLAY held 2-5 s)", rom, menu_tap, &tape_timing_rom, menu,
                    (size_t)menu_len, 0, 0, s_turbo_load);
    return ok;
}

static void histo(const char *what, const int *h)
{
    printf("      %-6s", what);
    for (int i = 0; i < 256; i++)
        if (h[i])
            printf(" %d:%d", i, h[i]);
    printf("\n");
}

int main(int argc, char **argv)
{
    const char *dir = "build", *out = NULL, *rom = NULL;
    char rom_buf[512];
    int app_rounds = 0, link_mode = 0, boot_mode = 0, request_mode = 0;
    const char *tape_path = NULL, *zxdb_script = NULL, *snap_path = NULL;
    int snap_damage = 0;
    double tape_extra = 5;
    double app_stretch = 1.0;
    double speeds[16] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    int n_speeds = 8, tries = 6;
    FILE *w = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--build") && i + 1 < argc)
            dir = argv[++i];
        else if (!strcmp(argv[i], "--app") && i + 1 < argc)
            app_rounds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--link"))
            link_mode = 1;
        else if (!strcmp(argv[i], "--snap") && i + 1 < argc)
            snap_path = argv[++i];
        else if (!strcmp(argv[i], "--damage"))
            snap_damage = 1;
        else if (!strcmp(argv[i], "--request"))
            request_mode = 1;
        else if (!strcmp(argv[i], "--boot"))
            boot_mode = 1;
        else if (!strcmp(argv[i], "--tape") && i + 1 < argc)
            tape_path = argv[++i];
        else if (!strcmp(argv[i], "--zxdb") && i + 1 < argc)
            zxdb_script = argv[++i];
        else if (!strcmp(argv[i], "--launch"))
            launch_dir = dir, launch_at = 1;
        else if (!strcmp(argv[i], "--extra") && i + 1 < argc)
            tape_extra = atof(argv[++i]);
        else if (!strcmp(argv[i], "--stretch") && i + 1 < argc)
            app_stretch = atof(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc)
            dump_path = argv[++i];
        else if (!strcmp(argv[i], "--rom") && i + 1 < argc)
            rom = argv[++i];
        else if (!strcmp(argv[i], "--write") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "--speeds") && i + 1 < argc) {
            char *s = argv[++i];
            n_speeds = 0;
            while (*s && n_speeds < 16) {
                speeds[n_speeds++] = strtod(s, &s);
                if (*s == ',')
                    s++;
            }
        } else
            die("usage: turbotest [--build DIR] [--write FILE] [--speeds 1,2,3] [--app ROUNDS] [--link] [--boot] [--request] [--snap FILE [--damage]] [--zxdb SCRIPT] [--tape FILE [--extra S] [--dump F.scr]] [--rom 48.rom]");
    }
    if (!rom) {
        const char *la = getenv("LOCALAPPDATA");
        snprintf(rom_buf, sizeof rom_buf, "%s/Programs/fuse/roms/48.rom", la ? la : ".");
        rom = rom_buf;
    }
    if (link_mode)
        return run_link(dir, rom) ? 0 : 1;
    if (boot_mode)
        return run_boot(dir, rom) ? 0 : 1;
    if (snap_path) {
        int r = run_snap(dir, rom, snap_path, snap_damage);
        return r == 1 ? 0 : r == 2 ? 2 : 1;
    }
    if (request_mode)
        return run_request(dir, rom) ? 0 : 1;
    if (zxdb_script)
        return run_zxdb(dir, rom, zxdb_script) ? 0 : 1;
    if (tape_path) {
        if (launch_at) {
            char path[600];
            launch_dir = dir;
            snprintf(path, sizeof path, "%s/zxdb.sym", dir);
            launch_at = sym(path, "start_load");
        }
        return run_tape(tape_path, rom, tape_extra) ? 0 : 1;
    }
    if (app_rounds) {
        distort_t d = { app_stretch, 0, 6 };
        return run_app(dir, rom, app_rounds, &d) ? 0 : 1;
    }
    load_harness(dir);
    if (out && !(w = fopen(out, "w")))
        die("can't write %s", out);
    if (w)
        fprintf(w, "; speeds.inc - made by host/turbo/turbotest; don't edit.\n"
                   "; Per speed: name (4 chars), bit/s, the modem's pulse lengths in T-states\n"
                   "; (zero, one, pilot, sync1, sync2, pilot pulses), the loader's\n"
                   "; parameters (zx/lib/turbo.asm TB_*).\n");

    printf("speed  bit/s   pulses 0/1   ok at  stretch       skew   params\n");
    for (int k = 0; k < n_speeds; k++) {
        tape_timing_t tm;
        uint8_t p[TB_SIZE];
        distort_t d = { 1.0, 0, 6 };
        double lo = 1.0, hi = 1.0;
        int skew = 0, ok;

        scaled(speeds[k], &tm);
        make_params(&tm, p);
        memset(rec_bit, 0, sizeof rec_bit);
        memset(rec_pair, 0, sizeof rec_pair);
        memset(rec_sync, 0, sizeof rec_sync);
        rec_on = 1;
        ok = works(p, &tm, &d, tries);
        rec_on = 0;
        if (ok) {
            for (d.stretch = 1.0; d.stretch > 0.3 && works(p, &tm, &d, tries); d.stretch -= 0.01)
                lo = d.stretch;
            for (d.stretch = 1.0; d.stretch < 3.0 && works(p, &tm, &d, tries); d.stretch += 0.01)
                hi = d.stretch;
            d.stretch = 1.0;
            for (d.skew = 0; d.skew < 2000 && works(p, &tm, &d, tries); d.skew += 2)
                skew = d.skew;
        }
        printf("%4.1fx  %5.0f  %4u/%-4u     %-5s  %.2f-%.2f    +-%-4d",
               speeds[k], 3500000.0 / (tm.zero + tm.one), tm.zero, tm.one,
               ok ? "yes" : "NO", lo, hi, skew);
        for (int i = 0; i < TB_SIZE; i++)
            printf(" %02X", p[i]);
        printf("\n");
        histo("bits", rec_bit);
        histo("pairs", rec_pair);
        histo("sync", rec_sync);
        if (w && ok) {
            char name[16];
            snprintf(name, sizeof name, "%g", speeds[k]);
            fprintf(w, "\tdb\t\"%-4.4s\"\n\tdw\t%ld\n\tdw\t%u,%u,%u,%u,%u,%u\n\tdb\t",
                    name, lround(3500000.0 / (tm.zero + tm.one)),
                    tm.zero, tm.one, tm.pilot, tm.sync1, tm.sync2, tm.pilot_data);
            for (int i = 0; i < TB_SIZE; i++)
                fprintf(w, "%s0x%02X", i ? "," : "", p[i]);
            fprintf(w, "\t; stretch %.2f-%.2f, skew +-%d\n", lo, hi, skew);
        }
    }
    if (w)
        fclose(w);
    return 0;
}
