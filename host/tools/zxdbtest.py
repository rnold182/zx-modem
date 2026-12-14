#!/usr/bin/env python3
"""zxdbtest.py - the zxdb service's records against live ZXDB replies.

    python host/tools/zxdbtest.py [--build build] [query ...]

For each query (default: a few), fetches search pages 0 and 1 the way the
modem does (components/zxdb's address), then every result's entry, saves
the JSON in build/zxdbjson/, runs host zxdbdump on it, and checks the
records against Python's own reading of the same JSON: ids, years,
availability, title and publisher (ASCII, cut as the modem cuts them), and
the files (tapes .tap/.tzx, then snapshots .z80/.sna, zipped or not; none
for a denied title; never from the "denied" folder). Exit 1 on a difference.

Why: the modem's walker sees the JSON as text; Python's json module is the
reference reading of the same bytes.

It talks to api.zxinfo.dk only (never the file host), through polite.py:
one request a second, and the run stops at the first refusal. Entries
already saved are reused.
"""
import json
import polite
import os
import subprocess
import sys

QUERIES = ['manic miner', 'dizzy', 'jet set', 'elite', 'skool daze']
AVAIL = {'Available': 0, 'MIA': 2, 'Never released': 3}
TITLE_MAX, NAME_MAX = 40, 30


def avail(t):
    if t and t.startswith('Distribution denied'):
        return 1
    return AVAIL.get(t, 4)


def ascii_ok(model, ref):
    """The modem's text against Python's: equal where Python's is ASCII."""
    ref = (ref or '')
    if all(32 <= ord(c) < 127 for c in ref):
        return model == ref[:len(model)] and len(model) == min(len(ref), len(model))
    return True                             # transliterated: not compared


def fetch(url, path):
    return str(polite.get(url, path)[0])


def dump(exe, *args):
    r = subprocess.run([exe, *args], capture_output=True, text=True, check=False)
    return r.returncode, r.stdout.splitlines()


def main(argv):
    build = 'build'
    queries = []
    i = 1
    while i < len(argv):
        if argv[i] == '--build':
            build, i = argv[i + 1], i + 1
        else:
            queries.append(argv[i])
        i += 1
    queries = queries or QUERIES
    exe = os.path.join(build, 'host', 'zxdbdump.exe' if os.name == 'nt' else 'zxdbdump')
    out = os.path.join(build, 'zxdbjson')
    os.makedirs(out, exist_ok=True)
    bad = checked = 0

    def fail(msg):
        nonlocal bad
        bad += 1
        print('  DIFF', msg)

    for q in queries:
        for page in (0, 1):
            rc, lines = dump(exe, 'url', q, str(page))
            url = lines[0]
            path = os.path.join(out, f'search-{q.replace(" ", "_")}-{page}.json')
            code = fetch(url, path)
            data = json.load(open(path, encoding='utf-8'))
            rc, lines = dump(exe, 'search', path, str(page))
            hits = data['hits']['hits']
            print(f'{q} page {page}: HTTP {code}, {len(hits)} of {data["hits"]["total"]["value"]}')
            if rc or not lines[0].startswith(f'total {data["hits"]["total"]["value"]} page {page} '
                                             f'count {len(hits)}'):
                fail(f'{q}/{page}: header {lines[:1]}')
                continue
            for h, line in zip(hits, lines[1:]):
                s = h['_source']
                f = line.split('|')
                pubs = s.get('publishers') or []
                checked += 1
                if int(f[0]) != int(h['_id']) or int(f[1]) != (s.get('originalYearOfRelease') or 0) \
                        or int(f[2]) != avail(s.get('availability')) \
                        or not ascii_ok(f[3], (s.get('title') or '')[:TITLE_MAX]) \
                        or not ascii_ok(f[4], (((pubs[0] or {}).get('name') if pubs else '')
                                               or '')[:NAME_MAX]):
                    fail(f'{h["_id"]}: {line}')
                # the entry
                epath = os.path.join(out, f'e{h["_id"]}.json')
                if not os.path.exists(epath):
                    fetch(f'https://api.zxinfo.dk/v5/entries/{h["_id"]}', epath)
                e = json.load(open(epath, encoding='utf-8'))['_source']
                rc, el = dump(exe, 'entry', epath)
                want = []
                if avail(e.get('availability')) != 1:
                    for kinds in (('.tap.zip', '.tzx.zip', '.tap', '.tzx'),   # tapes,
                                  ('.z80.zip', '.sna.zip', '.z80', '.sna')):  # then snapshots
                        for r in e.get('releases') or []:
                            for x in r.get('files') or []:
                                p = x['path']
                                if p.lower().endswith(kinds) \
                                        and p.startswith('/') and not p.startswith('/denied/') \
                                        and len(p) <= 160:
                                    want.append(p)
                want = want[:12]
                got = [x.split('|')[-1] for x in el[2:]]
                checked += 1
                if rc or got != want:
                    fail(f'entry {h["_id"]} files {got} != {want}')
    print(f'{checked} records checked, {bad} difference(s)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(polite.run(lambda: main(sys.argv)))
