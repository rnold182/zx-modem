/* snap.c - 48K snapshots as tape-link loads (snap.h). */
#include <stdio.h>
#include <string.h>
#include "snap.h"

#define REC_SIZE 23                 /* the stub's record (stub.asm) */

static uint16_t w16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* ---- Reading --------------------------------------------------------------- */

typedef struct {
    snap_put_fn put;
    void *arg;
    uint8_t buf[512];
    size_t off, n;                  /* buf holds n bytes for offset off */
    bool ok;
} out_t;

static void flush(out_t *o)
{
    if (o->n && o->ok)
        o->ok = o->put(o->arg, o->off, o->buf, o->n);
    o->off += o->n;
    o->n = 0;
}

static void emit(out_t *o, uint8_t b)
{
    o->buf[o->n++] = b;
    if (o->n == sizeof o->buf)
        flush(o);
}

/* A .z80 block: ED ED nn bb is nn copies of bb. Returns the input used, or
 * 0 if the output didn't come to exactly size bytes. */
static size_t unpack(out_t *o, const uint8_t *f, size_t n, size_t size)
{
    size_t i = 0, got = 0;

    while (got < size && i < n) {
        if (i + 3 < n && f[i] == 0xED && f[i + 1] == 0xED) {
            if (got + f[i + 2] > size)
                return 0;
            for (unsigned k = 0; k < f[i + 2]; k++)
                emit(o, f[i + 3]);
            got += f[i + 2];
            i += 4;
        } else {
            emit(o, f[i++]);
            got++;
        }
    }
    flush(o);
    return got == size ? i : 0;
}

static bool fail(char *msg, size_t size, const char *why)
{
    snprintf(msg, size, "%s", why);
    return false;
}

bool snap_read(const uint8_t *f, size_t n, bool sna, snap_regs_t *r, snap_put_fn put, void *arg,
               char *msg, size_t msg_size)
{
    static out_t o;

    memset(r, 0, sizeof *r);
    memset(&o, 0, sizeof o);
    o.put = put;
    o.arg = arg;
    o.ok = true;
    if (sna) {
        uint16_t sp;
        if (n != 27 + SNAP_RAM)
            return fail(msg, msg_size, n > 27 + SNAP_RAM ? "128K snapshot" : "Bad .sna file");
        r->i = f[0];
        r->hl2 = w16(f + 1);
        r->de2 = w16(f + 3);
        r->bc2 = w16(f + 5);
        r->af2 = w16(f + 7);
        r->hl = w16(f + 9);
        r->de = w16(f + 11);
        r->bc = w16(f + 13);
        r->iy = w16(f + 15);
        r->ix = w16(f + 17);
        r->iff1 = (f[19] >> 2) & 1;
        r->r = f[20];
        r->af = w16(f + 21);
        sp = w16(f + 23);
        r->im = f[25] & 3;
        r->border = f[26] & 7;
        if (sp < 0x4000 || sp == 0xFFFF)
            return fail(msg, msg_size, "Bad .sna stack");
        r->pc = w16(f + 27 + sp - 0x4000);  /* the PC was pushed */
        r->sp = (uint16_t)(sp + 2);
        for (size_t i = 0; i < SNAP_RAM; i++)  /* through RAM: f may be mapped */
            emit(&o, f[27 + i]);               /*   flash, and put write flash */
        flush(&o);
        return o.ok || fail(msg, msg_size, "Can't store the snapshot");
    }
    if (n < 30)
        return fail(msg, msg_size, "Bad .z80 file");
    r->af = (uint16_t)(f[0] << 8 | f[1]);
    r->bc = w16(f + 2);
    r->hl = w16(f + 4);
    r->pc = w16(f + 6);
    r->sp = w16(f + 8);
    r->i = f[10];
    {
        uint8_t fl = f[12] == 0xFF ? 1 : f[12];
        r->r = (uint8_t)((f[11] & 0x7F) | (fl & 1) << 7);
        r->border = (fl >> 1) & 7;
        r->de = w16(f + 13);
        r->bc2 = w16(f + 15);
        r->de2 = w16(f + 17);
        r->hl2 = w16(f + 19);
        r->af2 = (uint16_t)(f[21] << 8 | f[22]);
        r->iy = w16(f + 23);
        r->ix = w16(f + 25);
        r->iff1 = f[27] ? 1 : 0;
        r->im = f[29] & 3;
        if (r->im == 3)                     /* (seen in a file; no such mode) */
            r->im = 2;
        if (r->pc) {                        /* version 1: one 48K block */
            size_t body = n - 30;           /* (a compressed one ends 00 ED ED 00) */
            if (fl & 0x20) {
                if (!unpack(&o, f + 30, body, SNAP_RAM))
                    return fail(msg, msg_size, "Bad .z80 file");
            } else {
                if (body < SNAP_RAM)
                    return fail(msg, msg_size, "Bad .z80 file");
                for (size_t i = 0; i < SNAP_RAM; i++)
                    emit(&o, f[30 + i]);
                flush(&o);
            }
            return o.ok || fail(msg, msg_size, "Can't store the snapshot");
        }
    }
    {
        size_t extra, i;
        unsigned ver, hw, have = 0;
        if (n < 34)
            return fail(msg, msg_size, "Bad .z80 file");
        extra = w16(f + 30);
        ver = extra == 23 ? 2 : 3;
        if (n < 32 + extra || extra < 23)
            return fail(msg, msg_size, "Bad .z80 file");
        r->pc = w16(f + 32);
        hw = f[34];
        if ((ver == 2 && hw > 1) || (ver == 3 && hw != 0 && hw != 1 && hw != 3))
            return fail(msg, msg_size, "128K snapshot");
        if (f[37] & 0x80)
            return fail(msg, msg_size, "16K/+2 snapshot");
        for (i = 32 + extra; i + 3 <= n;) {
            size_t len = w16(f + i), base;
            unsigned page = f[i + 2];
            i += 3;
            base = page == 8 ? 0 : page == 4 ? 0x4000 : page == 5 ? 0x8000 : SIZE_MAX;
            if (len == 0xFFFF) {            /* stored: 16 KB */
                if (i + 16384 > n)
                    return fail(msg, msg_size, "Bad .z80 file");
                if (base != SIZE_MAX) {
                    o.off = base;
                    for (size_t k = 0; k < 16384; k++)
                        emit(&o, f[i + k]);
                    flush(&o);
                }
                i += 16384;
            } else {
                if (i + len > n)
                    return fail(msg, msg_size, "Bad .z80 file");
                if (base != SIZE_MAX) {
                    o.off = base;
                    if (!unpack(&o, f + i, len, 16384))
                        return fail(msg, msg_size, "Bad .z80 file");
                }
                i += len;
            }
            if (base != SIZE_MAX)
                have |= 1u << (page == 8 ? 0 : page - 3);
        }
        if (have != 7)
            return fail(msg, msg_size, "Bad .z80 file (pages)");
        return o.ok || fail(msg, msg_size, "Can't store the snapshot");
    }
}

/* ---- Planning -------------------------------------------------------------- */

bool snap_plan(const uint8_t *ram, const snap_regs_t *r, uint16_t e_len, snap_plan_t *p,
               char *msg, size_t msg_size)
{
    uint32_t sp = r->sp ? r->sp : 0x10000, t0 = sp - SNAP_TAIL, best = 0, best_at = 0;
    uint8_t best_val = 0;

    memset(p, 0, sizeof *p);
    if (sp < 0x4000 + SNAP_TAIL) {
        snprintf(msg, msg_size, "Stack at %04X", (unsigned)r->sp);
        return false;
    }
    for (uint32_t i = 0; i < SNAP_RAM;) {
        uint32_t j = i;
        while (j < SNAP_RAM && ram[j] == ram[i])
            j++;
        {   /* the run's pieces outside T and the jumper */
            uint32_t a = 0x4000 + i, b = 0x4000 + j;
            /* (below 0x8000 the ULA would slow the loader down: its
             *   timing has only ~11% to spare) */
            uint32_t cut[3][2] = { { 0x4000, 0x8000 }, { t0, sp }, { SNAP_JUMPER, SNAP_JUMPER_END } };
            uint32_t x[4] = { a }, y[4] = { b };
            int np = 1;
            for (int c = 0; c < 3; c++) {
                uint32_t nx[4], ny[4];
                int nn = 0;
                for (int k = 0; k < np; k++) {
                    if (y[k] <= cut[c][0] || x[k] >= cut[c][1]) {
                        nx[nn] = x[k], ny[nn++] = y[k];
                        continue;
                    }
                    if (x[k] < cut[c][0])
                        nx[nn] = x[k], ny[nn++] = cut[c][0];
                    if (y[k] > cut[c][1])
                        nx[nn] = cut[c][1], ny[nn++] = y[k];
                }
                np = nn;
                memcpy(x, nx, sizeof x);
                memcpy(y, ny, sizeof y);
            }
            for (int k = 0; k < np; k++)
                if (y[k] - x[k] > best) {
                    best = y[k] - x[k];
                    best_at = x[k];
                    best_val = ram[i];
                }
        }
        i = j;
    }
    if (best < e_len) {
        snprintf(msg, msg_size, "No room for the loader");
        return false;
    }
    p->e_start = (uint16_t)best_at;
    p->e_len = e_len;
    p->e_val = best_val;
    p->t_start = (uint16_t)t0;
    return true;
}

/* ---- The stub and the tail ------------------------------------------------ */

/* The package's trailer (zx/snap/stub.asm), the last 8 bytes:
 * [code length:2][relocations:2][record:2]["SN"] */
static bool trailer(const uint8_t *pkg, size_t n, uint16_t *code, uint16_t *nrel, uint16_t *rec)
{
    if (n < 8 || pkg[n - 2] != 'S' || pkg[n - 1] != 'N')
        return false;
    *code = w16(pkg + n - 8);
    *nrel = w16(pkg + n - 6);
    *rec = w16(pkg + n - 4);
    return (size_t)*code + 2u * *nrel + 8 <= n && *rec + REC_SIZE <= *code;
}

uint16_t snap_stub_len(const uint8_t *pkg, size_t n)
{
    uint16_t code, nrel, rec;

    return trailer(pkg, n, &code, &nrel, &rec) ? code : 0;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

size_t snap_stub(const uint8_t *pkg, size_t n, const snap_regs_t *r, const snap_plan_t *p,
                 uint8_t *out, size_t cap)
{
    uint16_t code, nrel, rec, b_start = (uint16_t)(p->e_start + p->e_len);
    uint8_t *q;

    if (!trailer(pkg, n, &code, &nrel, &rec) || code > cap)
        return 0;
    memcpy(out, pkg, code);
    for (unsigned k = 0; k < nrel; k++) {   /* every address in the code */
        uint16_t at = w16(pkg + code + 2 * k);
        if (at + 2u > code)
            return 0;
        put16(out + at, (uint16_t)(w16(out + at) + p->e_start));
    }
    q = out + rec;                          /* the record (stub.asm) */
    put16(q + 0, (uint16_t)(p->e_start - 0x4000));          /* block 0 length */
    put16(q + 2, b_start);                                  /* block 1 start */
    put16(q + 4, (uint16_t)(0x10000 - (b_start ? b_start : 0x10000)));   /* and length */
    q[6] = r->i;
    q[7] = r->im;
    q[8] = r->border;
    put16(q + 9, r->af2);
    put16(q + 11, r->bc2);
    put16(q + 13, r->de2);
    put16(q + 15, r->hl2);
    put16(q + 17, r->ix);
    put16(q + 19, r->iy);
    put16(q + 21, p->t_start);
    return code;
}

void snap_tail(const snap_regs_t *r, const snap_plan_t *p, uint8_t *t)
{
    uint16_t sp4 = (uint16_t)((r->sp ? r->sp : 0x10000) - 4);
    /* R counts the instructions after LD R,A up to the game's first: 7 */
    uint8_t rv = (uint8_t)(((r->r - 7) & 0x7F) | (r->r & 0x80));
    size_t k = 0;

    t[k++] = 0x21, put16(t + k, p->e_start), k += 2;                 /* ld hl,E */
    t[k++] = 0x11, put16(t + k, (uint16_t)(p->e_start + 1)), k += 2; /* ld de,E+1 */
    t[k++] = 0x01, put16(t + k, (uint16_t)(p->e_len - 1)), k += 2;   /* ld bc,len-1 */
    t[k++] = 0x36, t[k++] = p->e_val;                                /* ld (hl),v */
    t[k++] = 0xED, t[k++] = 0xB0;                                    /* ldir */
    t[k++] = 0x3E, t[k++] = rv;                                      /* ld a,r */
    t[k++] = 0xED, t[k++] = 0x4F;                                    /* ld r,a */
    t[k++] = 0x01, put16(t + k, r->bc), k += 2;                      /* ld bc,BC */
    t[k++] = 0x11, put16(t + k, r->de), k += 2;                      /* ld de,DE */
    t[k++] = 0x21, put16(t + k, r->hl), k += 2;                      /* ld hl,HL */
    t[k++] = 0x31, put16(t + k, sp4), k += 2;                        /* ld sp,SP-4 */
    t[k++] = 0xF1;                                                   /* pop af */
    t[k++] = r->iff1 ? 0xFB : 0x00;                                  /* ei / nop */
    t[k++] = 0xC9;                                                   /* ret */
    put16(t + k, r->af), k += 2;                                     /* F, A */
    put16(t + k, r->pc);                                             /* PC */
}

/* ---- The blocks -------------------------------------------------------------- */

void snap_img_init(snap_img_t *im, const uint8_t *ram, const snap_regs_t *r, const snap_plan_t *p)
{
    memset(im, 0, sizeof *im);
    im->ram = ram;
    im->plan = *p;
    snap_tail(r, p, im->tail);
    for (int b = 0; b < 2; b++) {
        uint32_t a = b ? (uint32_t)p->e_start + p->e_len : 0x4000, end = b ? 0x10000 : p->e_start;
        uint8_t sum = SNAP_FLAG;
        for (uint32_t x = a; x < end; x++)
            sum ^= snap_img_byte(im, (uint16_t)x);
        im->sums[b] = sum;
    }
}

uint8_t snap_img_byte(const snap_img_t *im, uint16_t addr)
{
    if (addr >= im->plan.t_start && (uint32_t)addr < (uint32_t)im->plan.t_start + SNAP_TAIL)
        return im->tail[addr - im->plan.t_start];
    return im->ram[addr - 0x4000];
}

size_t snap_img_block(snap_img_t *im, int block)
{
    uint32_t a = block ? (uint32_t)im->plan.e_start + im->plan.e_len : 0x4000;
    uint32_t b = block ? 0x10000 : im->plan.e_start;

    im->start = (uint16_t)a;
    im->len = (uint16_t)(b > a ? b - a : 0);
    im->sum = im->sums[block ? 1 : 0];
    return im->len ? (size_t)im->len + 2 : 0;
}

uint8_t snap_img_get(void *arg, size_t i)
{
    snap_img_t *im = arg;

    if (i == 0)
        return SNAP_FLAG;
    if (i <= im->len)
        return snap_img_byte(im, (uint16_t)(im->start + i - 1));
    return im->sum;
}
