#!/usr/bin/env python3
"""snapsurvey.py - Z5a: is loading snapshots (.sna, .z80) worth it, and can
the modem's plan (apps/zxdb/README.md, Z5) load them?

    python host/tools/snapsurvey.py [--entries N] [--seed S] [--snaps M]
                                    [--stub BYTES] [--tail BYTES] [--max-files F]

1. Picks N random ZXDB ids, keeps 48K software (machine type 16K or 48K,
   not 128K-only) and counts which titles have tape files, snapshot files,
   both or neither (a denied title counts as neither: it is never loaded).
2. Downloads up to M snapshots (one per title, snapshot-only titles first)
   and reads each the way the modem would: a 48K .sna or a .z80 (v1-v3,
   48K hardware), its RAM and registers.
3. For each, the plan: G = the longest run of one byte value in RAM (the
   loader stub runs there, refilled at the end), T = the TAIL bytes below
   the game's SP (the last code). Loadable if G holds STUB bytes outside
   T and outside the jumper in the printer buffer (0x5B00-0x5B3F), and T is
   in RAM (not the ROM, not wrapped).

Everything is cached in build/zxdbsurvey/ (later runs reuse it). Requests
go through polite.py: the ZXDB API one a second, snapshot downloads one per
10 s and at most F a run (default 10: the first survey's burst got this
connection blocked by the file host). A refusal stops the run.
"""
import io
import polite
import json
import os
import random
import sys
import zipfile

API = 'https://api.zxinfo.dk/v5/entries/%07d'
FILES = 'https://spectrumcomputing.co.uk'
MACHINES_48 = ('ZX-Spectrum 16K', 'ZX-Spectrum 16K/48K', 'ZX-Spectrum 48K', 'ZX-Spectrum 48K/128K')
TAPE = ('.tap', '.tzx')
SNAP = ('.sna', '.z80')
JUMPER = (0x5B00, 0x5B40)


def fetch(url, path):
    if os.path.exists(path):
        return True
    if os.path.exists(path + '.missing'):
        return False
    tmp = path + '.part'
    status, _ = polite.get(url, tmp)        # (stops the run on a refusal)
    if status != 200:
        if os.path.exists(tmp):
            os.remove(tmp)
        open(path + '.missing', 'w').close()
        return False
    os.replace(tmp, path)
    return True


def kind(path):
    p = path.lower()
    if p.endswith('.zip'):
        p = p[:-4]
    return 'tape' if p.endswith(TAPE) else 'snap' if p.endswith(SNAP) else None


# ---- Snapshots ---------------------------------------------------------------

class Bad(Exception):
    pass


def z80_block(data, size):
    """ED ED nn bb runs; stops at size bytes."""
    out = bytearray()
    i = 0
    while len(out) < size and i < len(data):
        if data[i] == 0xED and i + 3 < len(data) and data[i + 1] == 0xED:
            out += bytes([data[i + 3]]) * data[i + 2]
            i += 4
        else:
            out.append(data[i])
            i += 1
    if len(out) != size:
        raise Bad('compressed block short')
    return bytes(out)


def read_snap(name, b):
    """-> (ram 48K bytes, regs dict) or Bad."""
    if name.lower().endswith('.sna'):
        if len(b) != 49179:
            raise Bad('128K .sna' if len(b) > 49179 else '.sna size %d' % len(b))
        ram = bytearray(b[27:])
        sp = b[23] | b[24] << 8
        if sp < 0x4000 or sp > 0xFFFE:
            raise Bad('.sna SP %04X' % sp)
        pc = ram[sp - 0x4000] | ram[sp + 1 - 0x4000] << 8
        return bytes(ram), {'pc': pc, 'sp': (sp + 2) & 0xFFFF, 'fmt': 'sna'}
    h = b
    pc = h[6] | h[7] << 8
    sp = h[8] | h[9] << 8
    flags = h[12] if h[12] != 255 else 1
    if pc:                                  # version 1: 48K, one block
        body = h[30:]
        if flags & 0x20:
            end = body.find(b'\x00\xED\xED\x00')
            ram = z80_block(body[:end] if end >= 0 else body, 49152)
        else:
            ram = body[:49152]
            if len(ram) != 49152:
                raise Bad('v1 short')
        return ram, {'pc': pc, 'sp': sp, 'fmt': 'z80v1'}
    extra = h[30] | h[31] << 8
    pc = h[32] | h[33] << 8
    hw = h[34]
    ver = 2 if extra == 23 else 3
    if (ver == 2 and hw not in (0, 1)) or (ver == 3 and hw not in (0, 1, 3)):
        raise Bad('not 48K hardware (v%d hw %d)' % (ver, hw))
    if h[37] & 0x80:
        raise Bad('modified hardware (16K/+2)')
    i = 32 + extra
    pages = {}
    while i + 3 <= len(h):
        ln = h[i] | h[i + 1] << 8
        pg = h[i + 2]
        i += 3
        if ln == 0xFFFF:
            pages[pg] = h[i:i + 16384]
            i += 16384
        else:
            pages[pg] = z80_block(h[i:i + ln], 16384)
            i += ln
    if not all(p in pages for p in (8, 4, 5)):
        raise Bad('pages missing')
    return pages[8] + pages[4] + pages[5], {'pc': pc, 'sp': sp, 'fmt': 'z80v%d' % ver}


def plan(ram, regs, stub, tail):
    """The modem's plan: G (run), T (below SP). -> dict."""
    sp = regs['sp'] or 0x10000
    t0, t1 = sp - tail, sp
    res = {'sp': regs['sp'], 'pc': regs['pc']}
    if t0 < 0x4000:
        res['why'] = 'SP %04X: no room below it' % regs['sp']
        return res
    # runs of one value, cut by T and the jumper
    best = (0, 0, 0)
    i = 0
    n = len(ram)
    while i < n:
        j = i
        while j < n and ram[j] == ram[i]:
            j += 1
        a, b = 0x4000 + i, 0x4000 + j
        pieces = [(a, b)]                    # the pieces outside T and the jumper
        for lo, hi in ((t0, t1), JUMPER):
            nxt = []
            for x, y in pieces:
                if y <= lo or x >= hi:
                    nxt.append((x, y))
                else:
                    if x < lo:
                        nxt.append((x, lo))
                    if y > hi:
                        nxt.append((hi, y))
            pieces = nxt
        for x, y in pieces:
            if y - x > best[0]:
                best = (y - x, x, ram[i])
        i = j
    res['gap'], res['gap_at'], res['gap_val'] = best
    if best[0] < stub:
        res['why'] = 'longest run %d bytes' % best[0]
    return res


# ---- Survey -------------------------------------------------------------------

def main(argv):
    opts = {'--entries': 600, '--seed': 1, '--snaps': 200, '--stub': 350, '--tail': 32,
            '--max-files': polite.MAX_FILES}
    i = 1
    while i < len(argv):
        if argv[i] in opts and i + 1 < len(argv):
            opts[argv[i]] = int(argv[i + 1])
            i += 2
        else:
            sys.exit(__doc__)
    if opts['--max-files'] != polite.MAX_FILES:
        polite.allow_files(opts['--max-files'])
    out = os.path.join('build', 'zxdbsurvey')
    os.makedirs(out, exist_ok=True)
    rnd = random.Random(opts['--seed'])
    ids = rnd.sample(range(1, 40000), opts['--entries'])
    counts = {'tape only': 0, 'snapshot only': 0, 'both': 0, 'neither': 0}
    snap_titles = []                         # (snapshot-only?, id, title, path)
    seen = 0
    for n, eid in enumerate(ids):
        path = os.path.join(out, 'e%07d.json' % eid)
        if not fetch(API % eid, path):
            continue
        try:
            e = json.load(open(path, encoding='utf-8'))['_source']
        except (ValueError, KeyError):
            continue
        if e.get('contentType') != 'SOFTWARE' or e.get('machineType') not in MACHINES_48:
            continue
        seen += 1
        files = [x['path'] for r in e.get('releases') or [] for x in r.get('files') or []
                 if x.get('path', '').startswith('/') and not x['path'].startswith('/denied/')]
        denied = (e.get('availability') or '').startswith('Distribution denied')
        tapes = [p for p in files if kind(p) == 'tape'] if not denied else []
        snaps = [p for p in files if kind(p) == 'snap'] if not denied else []
        key = 'both' if tapes and snaps else 'tape only' if tapes else \
              'snapshot only' if snaps else 'neither'
        counts[key] += 1
        if snaps:
            snap_titles.append((not tapes, eid, e.get('title') or '?', snaps[0]))
        if (n + 1) % 50 == 0:
            print('  %d ids looked at, %d 48K titles' % (n + 1, seen), file=sys.stderr)
    print('%d random ids: %d are 48K software' % (len(ids), seen))
    for k, v in counts.items():
        print('  %-14s %4d  (%.0f%%)' % (k, v, 100.0 * v / max(seen, 1)))

    snap_titles.sort(key=lambda x: (not x[0], x[1]))
    results = {'ok': [], 'no room': [], 'refused': [], 'failed': []}
    for only, eid, title, p in snap_titles[:opts['--snaps']]:
        local = os.path.join(out, 's%07d-%s' % (eid, os.path.basename(p)))
        if not fetch(FILES + p, local):
            results['failed'].append((eid, title, 'download'))
            continue
        try:
            b = open(local, 'rb').read()
            name = os.path.basename(p)
            if name.lower().endswith('.zip'):
                z = zipfile.ZipFile(io.BytesIO(b))
                inner = [m for m in z.namelist() if m.lower().endswith(SNAP)]
                if not inner:
                    raise Bad('no snapshot in the zip')
                name = inner[0]
                b = z.read(name)
            ram, regs = read_snap(name, b)
        except Bad as ex:
            results['refused'].append((eid, title, str(ex)))
            continue
        except (zipfile.BadZipFile, IndexError, ValueError) as ex:
            results['failed'].append((eid, title, repr(ex)))
            continue
        r = plan(ram, regs, opts['--stub'], opts['--tail'])
        r.update(id=eid, title=title, only=only, fmt=regs['fmt'])
        results['no room' if 'why' in r else 'ok'].append(r)
    total = sum(len(v) for v in results.values())
    print('\n%d snapshots read (stub %d bytes, tail %d below SP):' % (total, opts['--stub'],
                                                                      opts['--tail']))
    for k in ('ok', 'no room', 'refused', 'failed'):
        print('  %-8s %4d' % (k, len(results[k])))
    gaps = sorted(r['gap'] for r in results['ok'] + results['no room'] if 'gap' in r)
    if gaps:
        print('  longest run: smallest %d, median %d bytes' % (gaps[0], gaps[len(gaps) // 2]))
        for lim in (256, 350, 512, 1024):
            print('    >= %4d bytes: %d of %d' % (lim, sum(g >= lim for g in gaps), len(gaps)))
    only = [r for r in results['ok'] + results['no room'] if r['only']]
    print('  snapshot-only titles read: %d, loadable %d' % (len(only),
                                                              sum('why' not in r for r in only)))
    for r in results['no room']:
        print('  no room: %07d %-30.30s %s' % (r['id'], r['title'], r['why']))
    for eid, title, why in results['refused'] + results['failed']:
        print('  refused: %07d %-30.30s %s' % (eid, title, why))
    return 0


if __name__ == '__main__':
    sys.exit(polite.run(lambda: main(sys.argv)))
