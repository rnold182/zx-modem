/* tzx.c - plays a .tzx or .tap image as a pulse stream (pull iterator).
 *
 * TZX 1.20 (https://worldofspectrum.net/TZXformat.html), the blocks real
 * tapes use: standard (0x10), turbo (0x11), pure tone (0x12), pulses
 * (0x13), pure data (0x14), direct recording (0x15), pause/stop (0x20),
 * groups (0x21/0x22), loops (0x24/0x25), stop if 48K (0x2A), signal level
 * (0x2B), and the information blocks, which are skipped. CSW (0x18),
 * generalized data (0x19), jumps and calls (0x23, 0x26, 0x27) and the
 * deprecated 0x16/0x17/0x40 are refused: tzx_next returns TZX_ERROR.
 *
 * Levels: a pulse normally starts with an edge (TAPE_LVL_TOGGLE). Direct
 * recordings and the pause after a block set the level instead. A pause
 * first ends the last pulse with an edge, holds 1 ms, then goes low for the
 * rest, as the TZX format asks.
 */
#include <string.h>
#include "tape.h"

enum { PH_BLOCK, PH_PILOT, PH_SYNC1, PH_SYNC2, PH_DATA, PH_PULSES, PH_DIRECT,
       PH_PAUSE, PH_PAUSE_LOW, PH_STOP, PH_END };

#define MS_T (TAPE_CPU_HZ / 1000)

static uint32_t rd(const uint8_t *p, int n)
{
    uint32_t v = 0;

    while (n--)
        v = v << 8 | p[n];
    return v;
}

void tzx_init(tzx_t *t, const uint8_t *data, size_t size)
{
    memset(t, 0, sizeof *t);
    t->d = data;
    t->n = size;
    t->tap = !(size >= 10 && memcmp(data, "ZXTape!\x1a", 8) == 0);
    t->pos = t->tap ? 0 : 10;
    t->phase = PH_BLOCK;
}

/* Bytes the block at d[pos] (its ID at d[pos]) takes after the ID, or 0 if
 * it runs past the end. */
static size_t block_len(const tzx_t *t, size_t pos, int *ok)
{
    const uint8_t *p = t->d + pos + 1;
    size_t left = t->n - pos - 1, len;

    *ok = 1;
#define NEED(x) do { if (left < (x)) { *ok = 0; return 0; } } while (0)
    switch (t->d[pos]) {
    case 0x10: NEED(4); len = 4 + rd(p + 2, 2); break;
    case 0x11: NEED(0x12); len = 0x12 + rd(p + 0x0F, 3); break;
    case 0x12: len = 4; break;
    case 0x13: NEED(1); len = 1 + 2u * p[0]; break;
    case 0x14: NEED(0x0A); len = 0x0A + rd(p + 7, 3); break;
    case 0x15: NEED(8); len = 8 + rd(p + 5, 3); break;
    case 0x16: case 0x17: case 0x18: case 0x19: NEED(4); len = 4 + rd(p, 4); break;
    case 0x20: case 0x23: case 0x24: len = 2; break;
    case 0x21: case 0x30: NEED(1); len = 1 + p[0]; break;
    case 0x22: case 0x25: case 0x27: len = 0; break;
    case 0x26: case 0x28: case 0x32: NEED(2); len = 2 + rd(p, 2) * (t->d[pos] == 0x26 ? 2 : 1); break;
    case 0x2A: len = 4; break;
    case 0x2B: len = 5; break;
    case 0x31: NEED(2); len = 2 + p[1]; break;
    case 0x33: NEED(1); len = 1 + 3u * p[0]; break;
    case 0x34: len = 8; break;
    case 0x35: NEED(0x14); len = 0x14 + rd(p + 0x10, 4); break;
    case 0x40: NEED(4); len = 4 + rd(p + 1, 3); break;
    case 0x5A: len = 9; break;
    default: *ok = 0; return 0;
    }
#undef NEED
    if (len > left)
        *ok = 0;
    return len;
}

/* Set up a data block: pilot pulses of pilot T-states (count 0: none),
 * syncs (0: none), data with zero/one pulses, used bits of the last byte,
 * pause in ms. */
static void start_data(tzx_t *t, uint16_t pilot, uint32_t pilots, uint16_t s1, uint16_t s2,
                       uint16_t zero, uint16_t one, uint8_t used, uint16_t pause,
                       const uint8_t *data, size_t len)
{
    t->pilot = pilot;
    t->count = pilots;
    t->sync1 = s1;
    t->sync2 = s2;
    t->zero = zero;
    t->one = one;
    t->data = data;
    t->len = len;
    t->bytepos = 0;
    t->bit = 0x80;
    t->half = 0;
    t->used = used ? used : 8;
    t->pause = pause;
    t->phase = pilots ? PH_PILOT : s1 ? PH_SYNC1 : len ? PH_DATA : PH_PAUSE;
}

/* Read the next block header and set the phase. Returns TZX_PULSE when a
 * block with a signal is set up, TZX_STOP / TZX_END / TZX_ERROR, or 3 to
 * go on reading blocks. */
static int next_block(tzx_t *t)
{
    const uint8_t *p;
    size_t len;
    int ok;

    if (t->pos >= t->n)
        return TZX_END;
    if (t->tap) {                           /* [len:2][block]: ROM timing */
        if (t->n - t->pos < 2)
            return TZX_END;
        len = rd(t->d + t->pos, 2);
        p = t->d + t->pos + 2;
        if (len > t->n - t->pos - 2)
            return TZX_ERROR;
        t->pos += 2 + len;
        t->block++;
        start_data(t, 2168, len && p[0] < 0x80 ? 8063 : 3223, 667, 735, 855, 1710, 8,
                   1000, p, len);
        return TZX_PULSE;
    }
    t->id = t->d[t->pos];
    len = block_len(t, t->pos, &ok);
    if (!ok)
        return TZX_ERROR;
    p = t->d + t->pos + 1;
    t->pos += 1 + len;
    t->block++;
    switch (t->id) {
    case 0x10:
        start_data(t, 2168, rd(p + 2, 2) && p[4] < 0x80 ? 8063 : 3223, 667, 735, 855, 1710, 8,
                   (uint16_t)rd(p, 2), p + 4, rd(p + 2, 2));
        return TZX_PULSE;
    case 0x11:
        start_data(t, (uint16_t)rd(p, 2), rd(p + 0x0A, 2), (uint16_t)rd(p + 2, 2),
                   (uint16_t)rd(p + 4, 2), (uint16_t)rd(p + 6, 2), (uint16_t)rd(p + 8, 2),
                   p[0x0C], (uint16_t)rd(p + 0x0D, 2), p + 0x12, rd(p + 0x0F, 3));
        return TZX_PULSE;
    case 0x12:
        start_data(t, (uint16_t)rd(p, 2), rd(p + 2, 2), 0, 0, 0, 0, 8, 0, NULL, 0);
        if (!t->count)
            return 3;
        t->phase = PH_PILOT;
        return TZX_PULSE;
    case 0x13:
        t->data = p + 1;
        t->count = p[0];
        t->phase = PH_PULSES;
        return t->count ? TZX_PULSE : 3;
    case 0x14:
        start_data(t, 0, 0, 0, 0, (uint16_t)rd(p, 2), (uint16_t)rd(p + 2, 2), p[4],
                   (uint16_t)rd(p + 5, 2), p + 0x0A, rd(p + 7, 3));
        return TZX_PULSE;
    case 0x15:
        t->tps = (uint16_t)rd(p, 2);
        t->pause = (uint16_t)rd(p + 2, 2);
        t->used = p[4] ? p[4] : 8;
        t->data = p + 8;
        t->len = rd(p + 5, 3);
        t->bytepos = 0;
        t->bit = 0x80;
        t->phase = t->len && t->tps ? PH_DIRECT : PH_PAUSE;
        return TZX_PULSE;
    case 0x20:
        t->pause = (uint16_t)rd(p, 2);
        if (!t->pause)
            return TZX_STOP;
        t->phase = PH_PAUSE;
        return TZX_PULSE;
    case 0x24:
        t->loop_count = (uint16_t)rd(p, 2);
        t->loop_pos = t->pos;
        return 3;
    case 0x25:
        if (t->loop_count > 1) {
            t->loop_count--;
            t->pos = t->loop_pos;
        }
        return 3;
    case 0x2A:
        return TZX_STOP;
    case 0x2B:
        t->set_level = p[4] ? TAPE_LVL_HIGH : TAPE_LVL_LOW;
        return 3;
    case 0x16: case 0x17: case 0x18: case 0x19: case 0x23: case 0x26: case 0x27: case 0x40:
        t->pos -= 1 + len;                  /* stay on it: say which */
        t->block--;
        return TZX_ERROR;
    default:                                /* groups, information */
        return 3;
    }
}

static int pulse(tzx_t *t, tape_pulse_t *out, uint32_t ts, uint8_t level)
{
    t->open = 1;                            /* its end needs an edge */
    out->tstates = ts;
    out->pause = false;
    out->level = level;
    if (t->set_level && level == TAPE_LVL_TOGGLE) {  /* after a 0x2B block */
        out->level = t->set_level;
        t->set_level = 0;
    }
    return TZX_PULSE;
}

int tzx_next(tzx_t *t, tape_pulse_t *out)
{
    for (;;) {
        switch (t->phase) {
        case PH_BLOCK: {
            int r;
            if (t->closing) {                   /* the stop or end after the edge */
                r = t->closing;
                t->closing = 0;
                if (r == TZX_END)
                    t->phase = PH_END;
                return r;
            }
            r = next_block(t);
            if (r == 3)
                continue;
            if ((r == TZX_STOP || r == TZX_END) && t->open) {
                /* the last pulse ends with an edge (a loader times every
                 * pulse between two), then the stop or the end */
                t->open = 0;
                t->closing = (uint8_t)r;
                out->tstates = MS_T;
                out->pause = true;
                out->level = TAPE_LVL_TOGGLE;
                return TZX_PULSE;
            }
            if (r == TZX_STOP)
                return TZX_STOP;            /* the next call goes on after it */
            if (r != TZX_PULSE) {
                t->phase = r == TZX_END ? PH_END : PH_STOP;
                return r;
            }
            continue;
        }
        case PH_PILOT:
            if (!t->count) {
                t->phase = t->sync1 ? PH_SYNC1 : t->len ? PH_DATA : t->id == 0x12 ? PH_BLOCK : PH_PAUSE;
                continue;
            }
            t->count--;
            return pulse(t, out, t->pilot, TAPE_LVL_TOGGLE);
        case PH_SYNC1:
            t->phase = t->sync2 ? PH_SYNC2 : t->len ? PH_DATA : PH_PAUSE;
            return pulse(t, out, t->sync1, TAPE_LVL_TOGGLE);
        case PH_SYNC2:
            t->phase = t->len ? PH_DATA : PH_PAUSE;
            return pulse(t, out, t->sync2, TAPE_LVL_TOGGLE);
        case PH_DATA: {
            uint32_t ts = (t->data[t->bytepos] & t->bit) ? t->one : t->zero;
            if (!(t->half ^= 1)) {          /* the bit's second pulse */
                t->bit >>= 1;
                if (!t->bit || (t->bytepos == t->len - 1 && t->bit == (0x80 >> t->used))) {
                    t->bit = 0x80;
                    if (++t->bytepos == t->len)
                        t->phase = PH_PAUSE;
                }
            }
            return pulse(t, out, ts, TAPE_LVL_TOGGLE);
        }
        case PH_PULSES:
            if (!t->count) {
                t->phase = PH_BLOCK;
                continue;
            }
            t->count--;
            out->tstates = rd(t->data, 2);
            t->data += 2;
            return pulse(t, out, out->tstates, TAPE_LVL_TOGGLE);
        case PH_DIRECT: {                   /* runs of equal samples, absolute levels */
            uint8_t lvl = (t->data[t->bytepos] & t->bit) ? TAPE_LVL_HIGH : TAPE_LVL_LOW;
            uint32_t ts = 0;
            while (t->phase == PH_DIRECT &&
                   ((t->data[t->bytepos] & t->bit) ? TAPE_LVL_HIGH : TAPE_LVL_LOW) == lvl) {
                ts += t->tps;
                t->bit >>= 1;
                if (!t->bit || (t->bytepos == t->len - 1 && t->bit == (0x80 >> t->used))) {
                    t->bit = 0x80;
                    if (++t->bytepos == t->len)
                        t->phase = PH_PAUSE;
                }
            }
            out->tstates = ts;
            out->pause = false;
            out->level = lvl;
            t->open = 1;
            return TZX_PULSE;
        }
        case PH_PAUSE:
            if (!t->pause) {
                t->phase = PH_BLOCK;
                continue;
            }
            /* end the last pulse with an edge, 1 ms, then low for the rest */
            t->phase = t->pause > 1 ? PH_PAUSE_LOW : PH_BLOCK;
            t->open = 0;
            out->tstates = MS_T;
            out->pause = true;
            out->level = TAPE_LVL_TOGGLE;
            return TZX_PULSE;
        case PH_PAUSE_LOW:
            t->phase = PH_BLOCK;
            out->tstates = (uint32_t)(t->pause - 1) * MS_T;
            out->pause = true;
            out->level = TAPE_LVL_LOW;
            return TZX_PULSE;
        case PH_STOP:
            return TZX_ERROR;
        default:
            return TZX_END;
        }
    }
}

int tzx_scan(const uint8_t *data, size_t size, tzx_info_t *info)
{
    tzx_t t;
    tape_pulse_t p;
    uint64_t ts = 0;
    int r;

    memset(info, 0, sizeof *info);
    tzx_init(&t, data, size);
    info->tzx = !t.tap;
    while ((r = tzx_next(&t, &p)) != TZX_END) {
        if (r == TZX_ERROR) {
            info->bad_block = t.block + 1;
            info->bad_id = t.tap || t.pos >= t.n ? 0 : t.d[t.pos];
            return TZX_ERROR;
        }
        if (r == TZX_STOP)
            info->stops++;
        else
            ts += p.tstates;
    }
    info->blocks = t.block;
    info->seconds = (uint32_t)(ts / TAPE_CPU_HZ);
    return TZX_END;
}
