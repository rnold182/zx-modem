/*
 * snap.h - 48K snapshots (.sna, .z80) loaded through the tape link: the
 * tape service's snapshot path (docs/link-protocol.md 6.5, ZXDB Loader Z5).
 *
 * Plain C99, shared by the firmware and the host tests.
 *
 * How a snapshot loads (apps/zxdb/README.md, Z5):
 *  - The modem reads the snapshot into a 48K RAM image (snap_read) and
 *    plans (snap_plan): E, a run of one byte value in that image where the
 *    loader stub can run (from 0x8000 up: the ULA slows code down below,
 *    and the loader's timing has little to spare), and T,
 *    the SNAP_TAIL bytes just below the game's SP (free memory: the next
 *    interrupt would overwrite it).
 *  - The client gets the stub (zx/snap/stub.asm, relocated for E and given
 *    the registers: snap_stub), moves it there and runs it. The stub asks
 *    for the memory (tape service M) and loads two blocks: 0x4000 up to E,
 *    and after E up to 0xFFFF, with T holding the tail code (snap_tail).
 *  - Then it sets I, IM, the border, IX, IY and the other registers' second
 *    set, and jumps to T, which refills E with its value, sets R, BC, DE,
 *    HL, SP, AF and the interrupts, and returns into the game.
 */
#ifndef SNAP_H
#define SNAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SNAP_RAM     49152          /* 0x4000-0xFFFF */
#define SNAP_TAIL    36             /* the tail code below SP */
#define SNAP_FLAG    0x92           /* the memory blocks' flag byte */
#define SNAP_JUMPER  0x5B00         /* the client's jumper (printer buffer) */
#define SNAP_JUMPER_END 0x5B40

typedef struct {
    uint16_t af, bc, de, hl, af2, bc2, de2, hl2, ix, iy;
    uint16_t sp, pc;                /* sp: as the game runs (a .sna's PC popped) */
    uint8_t i, r, im, iff1, border;
} snap_regs_t;

/* Where the RAM image goes: n bytes at offset off (0 = 0x4000), in any
 * order. Return false to give up. */
typedef bool (*snap_put_fn)(void *arg, size_t off, const uint8_t *d, size_t n);

/* Reads a 48K snapshot (sna: a .sna, else a .z80 v1-v3 for 48K hardware).
 * Returns true, or false with msg set ("128K snapshot", ...). */
bool snap_read(const uint8_t *f, size_t n, bool sna, snap_regs_t *r, snap_put_fn put, void *arg,
               char *msg, size_t msg_size);

typedef struct {
    uint16_t e_start, e_len;        /* the stub's place: a run of e_val */
    uint8_t e_val;
    uint16_t t_start;               /* the tail: SNAP_TAIL bytes up to SP */
} snap_plan_t;

/* Plans E (e_len bytes: the stub with its stack) and T for the RAM image.
 * False (msg set) if there is no room. */
bool snap_plan(const uint8_t *ram, const snap_regs_t *r, uint16_t e_len, snap_plan_t *p,
               char *msg, size_t msg_size);

/* The stub package (zx/snap/stub.asm: code at 0, relocation table, trailer):
 * its length with the stack (e_len for snap_plan), 0 if the package is
 * broken. */
uint16_t snap_stub_len(const uint8_t *pkg, size_t n);

/* The stub for this plan, ready to run at e_start: relocated, with the
 * registers and the block addresses in its record. Returns its length. */
size_t snap_stub(const uint8_t *pkg, size_t n, const snap_regs_t *r, const snap_plan_t *p,
                 uint8_t *out, size_t cap);

/* The tail code (SNAP_TAIL bytes, for t_start). */
void snap_tail(const snap_regs_t *r, const snap_plan_t *p, uint8_t *tail);

/* The memory blocks as the stub loads them: block 0 is 0x4000 up to E,
 * block 1 after E up to 0xFFFF (either may be empty). get gives byte i of
 * the whole block (flag, data, checksum) from the RAM image with the tail
 * laid over it. */
typedef struct {
    const uint8_t *ram;             /* the RAM image (may be mapped flash) */
    snap_plan_t plan;
    uint8_t tail[SNAP_TAIL];
    uint8_t sums[2];                /* both blocks' checksums (worked out once:
                                     *   get runs while the pulses go out) */
    uint16_t start, len;            /* the block being played */
    uint8_t sum;                    /* its checksum */
} snap_img_t;

void snap_img_init(snap_img_t *im, const uint8_t *ram, const snap_regs_t *r, const snap_plan_t *p);
/* Selects block 0 or 1; returns its tape length (flag + data + checksum),
 * 0 if empty. */
size_t snap_img_block(snap_img_t *im, int block);
uint8_t snap_img_get(void *im, size_t i);
/* A byte of the RAM as loaded (tail included), addr 0x4000-0xFFFF. */
uint8_t snap_img_byte(const snap_img_t *im, uint16_t addr);

#ifdef __cplusplus
}
#endif

#endif
