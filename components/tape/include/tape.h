/*
 * tape.h - portable ZX Spectrum tape signal library.
 *
 * Plain C99, no platform dependencies: shared by the ESP32 firmware and the
 * host tools. All durations are in Z80 T-states at 3.5 MHz, the unit the ROM
 * timings are defined in; each consumer converts at its own edge (WAV samples,
 * RMT ticks, timer microseconds).
 */
#ifndef TAPE_H
#define TAPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TAPE_CPU_HZ 3500000u    /* 48K Z80 clock: 1 T-state ~ 0.2857 us */

/* ---- Timing ------------------------------------------------------------- */

typedef struct {
    uint16_t pilot;         /* T-states per pilot pulse */
    uint16_t sync1;         /* first sync pulse */
    uint16_t sync2;         /* second sync pulse */
    uint16_t zero;          /* each of the two pulses of a 0 bit */
    uint16_t one;           /* each of the two pulses of a 1 bit */
    uint16_t pilot_header;  /* pilot pulses when flag < 0x80 */
    uint16_t pilot_data;    /* pilot pulses when flag >= 0x80 */
    uint16_t pause_ms;      /* silence after the block */
} tape_timing_t;

/* Standard ROM SA-BYTES timing: 2168/667/735/855/1710, 8063/3223 pulses. */
extern const tape_timing_t tape_timing_rom;

/* ---- Blocks -------------------------------------------------------------
 * A block is the byte sequence on tape: flag, payload, checksum, where the
 * checksum is the XOR of all preceding bytes (so XOR over a whole valid
 * block is 0).
 */

/* XOR of n bytes. */
uint8_t tape_checksum(const uint8_t *p, size_t n);

/* Build flag + payload + checksum into out. Returns the block length
 * (n + 2), or 0 if out_size is too small. */
size_t tape_make_block(uint8_t flag, const uint8_t *payload, size_t n,
                       uint8_t *out, size_t out_size);

/* ---- Encoder: pull iterator ---------------------------------------------
 * Produces the pulse sequence for one block: pilot, sync1, sync2, two pulses
 * per bit (MSB first), then a pause. The output level toggles at the start of
 * every pulse, the pause included: that last edge ends the final data pulse
 * (a loader times each pulse between two edges), then the pause holds the
 * level.
 *
 * Pull model so the same state machine feeds both the WAV writer (a simple
 * loop) and the ESP32 RMT encoder (which asks for N symbols at a time).
 */

/* How a pulse starts: with an edge (the usual), or at a set level (TZX
 * direct recordings and pauses; an edge only if the level changes). */
enum { TAPE_LVL_TOGGLE = 0, TAPE_LVL_LOW = 1, TAPE_LVL_HIGH = 2 };

typedef struct {
    uint32_t tstates;   /* duration of this pulse */
    bool     pause;     /* true: the trailing silence (one edge, then hold) */
    uint8_t  level;     /* TAPE_LVL_* */
} tape_pulse_t;

typedef struct {
    const tape_timing_t *tm;
    const uint8_t *blk;
    uint8_t (*get)(void *arg, size_t i);   /* or byte i from here (tape_enc_init_get) */
    void    *get_arg;
    size_t   len;
    size_t   pos;       /* current byte */
    uint32_t count;     /* pulses left in the current phase */
    uint8_t  phase;     /* pilot / sync / data / pause / done */
    uint8_t  bit;       /* current bit mask */
    uint8_t  half;      /* 0 or 1: which pulse of the bit */
} tape_enc_t;

void tape_enc_init(tape_enc_t *e, const tape_timing_t *tm,
                   const uint8_t *blk, size_t len);

/* The same for a block that isn't in memory as one piece: byte i (flag,
 * data, checksum) comes from get(arg, i), as the pulses need it (the
 * modem's snapshot blocks: flash with a few bytes laid over it). */
void tape_enc_init_get(tape_enc_t *e, const tape_timing_t *tm,
                       uint8_t (*get)(void *arg, size_t i), void *arg, size_t len);

/* Next pulse into *out. Returns false when the block (incl. pause) is done. */
bool tape_enc_next(tape_enc_t *e, tape_pulse_t *out);

/* ---- Decoder: push state machine ----------------------------------------
 * Fed with the duration between consecutive edges. Polarity-free: only
 * durations matter. Bits are classified by the sum of their two pulses.
 */

typedef enum {
    TAPE_DEC_NONE = 0,      /* nothing completed yet */
    TAPE_DEC_BLOCK_OK,      /* block in buffer, checksum valid */
    TAPE_DEC_BLOCK_BAD,     /* block in buffer, checksum or framing error */
    TAPE_DEC_OVERFLOW       /* block longer than the buffer (truncated) */
} tape_dec_event_t;

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;           /* bytes of the last/current block (<= cap) */
    uint32_t pilot_run;     /* consecutive pilot-length pulses seen */
    uint32_t prev;          /* first pulse of a pending bit pair */
    uint8_t  state;         /* hunt / pilot / sync / data */
    uint8_t  cur;           /* byte being assembled */
    uint8_t  nbits;         /* bits in cur */
} tape_dec_t;

void tape_dec_init(tape_dec_t *d, uint8_t *buf, size_t cap);

/* Feed one edge-to-edge duration. */
tape_dec_event_t tape_dec_feed(tape_dec_t *d, uint32_t tstates);

/* Signal end of input or a long gap: finishes any block in progress. */
tape_dec_event_t tape_dec_end(tape_dec_t *d);

/* ---- .tzx / .tap player (tzx.c) -----------------------------------------
 * A whole tape image in memory as a pulse stream: a .tzx (by its signature)
 * or a .tap (ROM timing, 1 s after each block). tzx_next gives one pulse at
 * a time; TZX_STOP means the tape stops there (a "stop the tape" block: the
 * next call goes on after it, when the user presses PLAY).
 */

enum { TZX_ERROR = -1, TZX_END = 0, TZX_PULSE = 1, TZX_STOP = 2 };

typedef struct {
    const uint8_t *d;
    size_t n, pos;
    bool tap;
    uint8_t id, phase, half, used, bit, set_level, open, closing;
    uint16_t pilot, sync1, sync2, zero, one, pause, tps, loop_count;
    uint32_t count, block;
    const uint8_t *data;
    size_t len, bytepos, loop_pos;
} tzx_t;

typedef struct {
    bool tzx;           /* a .tzx (else a .tap) */
    uint32_t blocks;    /* blocks in the file */
    uint32_t seconds;   /* playing time, without the waits at stops */
    uint32_t stops;     /* "stop the tape" points (multi-load games) */
    uint32_t bad_block; /* TZX_ERROR: the block (1 = first) ... */
    uint8_t bad_id;     /* ... and its ID (0: the file is cut or malformed) */
} tzx_info_t;

void tzx_init(tzx_t *t, const uint8_t *data, size_t size);

/* TZX_PULSE (*out set), TZX_STOP, TZX_END, or TZX_ERROR (a block this
 * player can't play, or a malformed file). */
int tzx_next(tzx_t *t, tape_pulse_t *out);

/* Checks a whole image (every block playable) and measures it. Returns
 * TZX_END if it can be played, else TZX_ERROR with info->bad_*. */
int tzx_scan(const uint8_t *data, size_t size, tzx_info_t *info);

/* ---- .tap container (in memory) -----------------------------------------
 * A .tap file is a sequence of [length:2 LE][block]. These work on memory
 * buffers so they stay portable; host tools do the file I/O.
 */

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t pos;
} tapfile_reader_t;

void tapfile_reader_init(tapfile_reader_t *r, const uint8_t *data, size_t size);

/* Next block: 1 = blk and len set, 0 = end of data, -1 = malformed. */
int tapfile_next(tapfile_reader_t *r, const uint8_t **blk, size_t *len);

/* Append [len][blk] at out. Returns bytes written (len + 2), or 0 if it
 * doesn't fit or len > 65535. */
size_t tapfile_write_block(uint8_t *out, size_t cap,
                           const uint8_t *blk, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* TAPE_H */
