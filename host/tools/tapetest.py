#!/usr/bin/env python3
"""tapetest.py - real game tapes through the modem's TZX player, in an emulated 48K.

    python host/tools/tapetest.py [--fetch N] [--launch] [--build build]

--fetch N   have N tapes first: 48K games that ZXDB lists as "Available",
            through the ZXDB API (api.zxinfo.dk v5) and Spectrum Computing,
            into build/tapes/ (kept: later runs reuse them, no network).
            Downloads go through polite.py: one per 10 s, and at most 10
            in a run (run it again later for more; please don't raise it).
--launch    load each one as the ZXDB Loader does: the fast start to the
            menu, the app's start_load (LOAD "" on a power-on machine).
            Without it: LOAD "" typed on a freshly started 48K.

Each tape runs through host/turbo/turbotest --tape: components/tape/tzx.c
plays it into the emulated 48K's EAR (pressing ENTER after each "stop the
tape" point), and the test fails on a ROM "R Tape loading error" or when
the program is still in the ROM's tape routines at the end. Screens go to
build/tapes/scr/ (.scr). The tapes stay out of git (their own licences).

Why this works as a test: the same player code runs in the firmware, and
the emulated 48K runs the real ROM and the games' own loaders, with the
ULA's I/O contention, so a timing or level mistake shows up as a load error
the way it would on the real machine.
"""
import io
import polite
import json
import os
import subprocess
import sys
import zipfile

API = 'https://api.zxinfo.dk/v5'
FILES = 'https://spectrumcomputing.co.uk'
QUERIES = ['dizzy', 'codemasters', 'mastertronic', 'firebird', 'alternative', 'zeppelin',
           'players', 'atlantis', 'cult', 'bulldog']


def get(url, binary=False):
    status, body = polite.get(url)          # (stops the run on a refusal)
    if status != 200:
        return b'' if binary else None
    return body if binary else json.loads(body or b'null')


def fetch(n, out):
    os.makedirs(out, exist_ok=True)
    have = {f[:-4] for f in os.listdir(out) if f.endswith('.tzx')}
    if len(have) >= n:                      # enough already: no requests
        return
    for q in QUERIES:
        s = get(f'{API}/search/{q}?size=25&mode=tiny&contenttype=SOFTWARE'
                f'&machinetype=ZX-Spectrum%2048K&availability=Available&genretype=GAMES')
        for h in (s or {}).get('hits', {}).get('hits', []):
            if len(have) >= n:
                return
            eid = h['_id']
            if eid in have:
                continue
            e = (get(f'{API}/entries/{eid}') or {}).get('_source') or {}
            paths = [f['path'] for r in e.get('releases') or [] for f in r.get('files') or []
                     if f['path'].lower().endswith('.tzx.zip')]
            if not paths:
                continue
            try:
                z = zipfile.ZipFile(io.BytesIO(get(FILES + paths[0], True)))
                name = next(x for x in z.namelist() if x.lower().endswith('.tzx'))
                data = z.read(name)
            except Exception as ex:      # a bad download: skip it
                print(f'{eid}: {ex}')
                continue
            open(os.path.join(out, eid + '.tzx'), 'wb').write(data)
            have.add(eid)
            print(f'{eid} {e["title"]}')


def main(argv):
    build, n, launch = 'build', 0, False
    i = 1
    while i < len(argv):
        if argv[i] == '--fetch':
            n, i = int(argv[i + 1]), i + 1
        elif argv[i] == '--launch':
            launch = True
        elif argv[i] == '--build':
            build, i = argv[i + 1], i + 1
        else:
            sys.exit(__doc__)
        i += 1
    tapes = os.path.join(build, 'tapes')
    if n:
        fetch(n, tapes)
    exe = os.path.join(build, 'host', 'turbotest.exe' if os.name == 'nt' else 'turbotest')
    os.makedirs(os.path.join(tapes, 'scr'), exist_ok=True)
    files = sorted(f for f in os.listdir(tapes) if f.endswith(('.tzx', '.tap')))
    if not files:
        sys.exit(f'no tapes in {tapes}: run with --fetch 10 first')
    bad = 0
    for f in files:
        cmd = [exe, '--build', build, '--tape', os.path.join(tapes, f),
               '--dump', os.path.join(tapes, 'scr', os.path.splitext(f)[0] + '.scr')]
        if launch:
            cmd.insert(1, '--launch')
        r = subprocess.run(cmd, capture_output=True, text=True, check=False)
        line = [x for x in r.stdout.splitlines() if 'fast start' not in x]
        print(line[-1] if line else f'  {f}: no output')
        bad += r.returncode != 0
    print(f'{len(files) - bad} of {len(files)} loaded')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(polite.run(lambda: main(sys.argv)))
