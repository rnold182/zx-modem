r"""zx-vvv's forms in use (M8b) and sent (M8c), checked against the reference.

Each case drives zx-vvv's real code (zxfuzz in an emulated 48K) with a key
script on testpages/forms/use.8tml, takes the screen, and compares its text
with what the reference tool draws for the same page with the change
written in: typing "abc" into a field must look like the page with
value=abc on it, ticking a box like `checked`, choosing an option like a
"+" on it. An area's text isn't drawn by the reference (it always shows an
area empty), so those rows are given here.

    python apps/zx-vvv/host/formtest.py [--build build]

Sending (M8c): zxfuzz notes every request zx-vvv makes; the form's P
request must hold exactly the encoded data (application/x-www-form-
urlencoded, page order), and a page reached through a GET form with a
password must not be kept in the history.

Key scripts: ~E ENTER, ~C CAPS+1, ~X CAPS+3, ~D CAPS+0 (delete), ~L ~R
CAPS+5/8; anything else as typed. The focus order on the page: 1 Name,
2 Pw, 3 Tick, 4 One, 5 Two, 6 Pick, 7 Note, 8 Clear, 9 Go.
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(HERE, 'fuzz'))
sys.path.insert(0, os.path.join(ROOT, 'host', 'tools'))
import difftest  # noqa: E402  (reference rendering, screen decoding)
import zxscreen  # noqa: E402

PAGE = os.path.join(ROOT, 'apps', 'zx-vvv', 'testpages', 'forms', 'use.8tml')
GET_PAGE = os.path.join(ROOT, 'apps', 'zx-vvv', 'testpages', 'forms', 'get.8tml')
HOME = 'https://t8wn.com/index.8tml'      # where zxfuzz serves the page


def focus(n):
    """6 pressed n times: the n-th link or field on the screen."""
    return '6' * n


def change(line_start, edit):
    """A change to the page: the line starting with line_start, edited."""
    return (line_start, edit)


AREA_EMPTY = '[' + '_' * 30 + ']'


def box(text):
    return '[' + (text + '_' * 30)[:30] + ']'


# (name, keys, changes to the page, or rows to replace: {row text: new})
CASES = [
    ('text: typed and kept', focus(1) + '~Eabc~E',
     [change('? text t', lambda l: l.replace('max=12', 'max=12 value=abc'))], None),
    ('text: cancelled', focus(1) + '~Eabc~C', [], None),
    ('text: CAPS+3 clears, then typed', focus(1) + '~Eab~Xcd~E',
     [change('? text t', lambda l: l.replace('max=12', 'max=12 value=cd'))], None),
    ('text: max= is the limit', focus(1) + '~Eabcdefghijklmno~E',
     [change('? text t', lambda l: l.replace('max=12', 'max=12 value=abcdefghijkl'))], None),
    ('text: move and delete', focus(1) + '~Eabc~L~L~Dx~E',
     [change('? text t', lambda l: l.replace('max=12', 'max=12 value=xbc'))], None),
    ('text: edited again', focus(1) + '~Eabc~E~E~Dd~E',
     [change('? text t', lambda l: l.replace('max=12', 'max=12 value=abd'))], None),
    ('password: masked', focus(2) + '~Esecret~E',
     [change('? password p', lambda l: l.replace('? password p', '? password p value=secret'))], None),
    ('check: ticked', focus(3) + '~E',
     [change('? check c', lambda l: l.replace('? check c', '? check c checked'))], None),
    ('check: ticked and unticked', focus(3) + '~E~E', [], None),
    ('radio: the other one', focus(5) + '~E',
     [change('? radio r value=1', lambda l: l.replace(' checked', '')),
      change('? radio r value=2', lambda l: l.replace('value=2', 'value=2 checked'))], None),
    ('radio: back to the first', focus(5) + '~E7~E', [], None),
    ('select: the next option', focus(6) + '~E6~E',
     [change('+ b', lambda l: '- ' + l[2:]), change('- c', lambda l: '+ ' + l[2:])], None),
    ('select: menu cancelled', focus(6) + '~E6~C', [], None),
    ('reset: all back', focus(1) + '~Eabc~E66~E66~E' + '6' * 3 + '~E', [], None),
    ('area: two lines', focus(7) + '~Ehello~Eworld~C', [],
     {0: box('hello'), 1: box('world')}),
    ('area: cancelled', focus(7) + '~Ehello~X', [], None),
    ('area: a long line wraps', focus(7) + '~E' + 'x' * 35 + '~C', [],
     {0: box('x' * 30), 1: box('x' * 5)}),
]


# Sending: (name, page, keys, the requests made, in order)
SENDS = [
    ("send: the page's values", PAGE, focus(9) + '~E',
     ['G ' + HOME, 'G https://t8wn.com/site.8ss',
      'P post https://t8wn.com/f t=&p=&r=1&s=b&m=&go=']),
    ('send: every field changed', PAGE,
     focus(1) + '~Ea b&c~E' + '6~Epw~E' + '6~E' + '66~E' + '6~E6~E' + '6~Ex~Ey~C' + '66~E',
     ['G ' + HOME, 'G https://t8wn.com/site.8ss',
      'P post https://t8wn.com/f t=a+b%26c&p=pw&c=on&r=2&s=c&m=x%0D%0Ay&go=']),
    ('send: GET, its page not in the history (password)', GET_PAGE,
     focus(1) + '~Ezx 1~E6~Es&c~E6~E' + 'h' + 'B',
     ['G ' + HOME, 'G https://t8wn.com/site.8ss',
      'P get https://t8wn.com/find?x=1 q=zx+1&pw=s%26c&go=Find+it',
      'G ' + HOME,            # H
      'G ' + HOME]),          # B: the form's page, not find?...&pw=...
]


def requests_of(page, keys, build):
    with tempfile.TemporaryDirectory() as tmp:
        log = os.path.join(tmp, 'requests.txt')
        out = subprocess.run([os.path.join(build, 'host', 'zxfuzz'), '--build', build, 'run', page,
                              '--keys', keys, '--requests', log], capture_output=True, text=True)
        if not out.stdout.startswith('ok'):
            return None, (out.stdout + out.stderr).strip()
        return open(log, encoding='latin-1').read().split('\n')[:-1], None


def expected(changes, area_rows):
    lines = open(PAGE, encoding='utf-8').read().split('\n')
    for start, edit in changes:
        hits = [i for i, l in enumerate(lines) if l.startswith(start)]
        assert len(hits) == 1, start
        lines[hits[0]] = edit(lines[hits[0]])
    with tempfile.NamedTemporaryFile('w', suffix='.8tml', delete=False, newline='\n') as f:
        f.write('\n'.join(lines))
        path = f.name
    try:
        rows = difftest.reference(path)
    finally:
        os.remove(path)
    if area_rows:
        first = next(i for i, r in enumerate(rows) if r == 'Note') + 1   # the area's boxes
        for k, text in area_rows.items():
            rows[first + k] = text
    return rows


def screen_rows(keys, build, font):
    with tempfile.TemporaryDirectory() as tmp:
        scr = os.path.join(tmp, 'screen.scr')
        out = subprocess.run([os.path.join(build, 'host', 'zxfuzz'), '--build', build, 'run', PAGE,
                              '--keys', keys, '--dump', scr], capture_output=True, text=True)
        if not out.stdout.startswith('ok') or not os.path.exists(scr):
            return None, (out.stdout + out.stderr).strip()
        data = open(scr, 'rb').read()
    rows = [''.join(difftest.cell_text(data, r, c, font) for c in range(32)).rstrip() for r in range(1, 23)]
    while rows and rows[-1] == '':
        rows.pop()
    return rows, None


def main(argv):
    build = argv[argv.index('--build') + 1] if '--build' in argv else os.path.join(ROOT, 'build')
    font = zxscreen.load_font(zxscreen.DEFAULT_ROM)
    bad = 0
    for name, keys, changes, area_rows in CASES:
        want = expected(changes, area_rows)
        got, err = screen_rows(keys, build, font)
        if got == want:
            print(f'ok    {name}')
            continue
        bad += 1
        print(f'FAIL  {name}  (keys {keys})' + (f': {err}' if err else ''))
        if got:
            for i in range(max(len(got), len(want))):
                g = got[i] if i < len(got) else '<none>'
                w = want[i] if i < len(want) else '<none>'
                if g != w:
                    print(f'        row {i + 1}: want |{w}|\n                got  |{g}|')
    for name, page, keys, want in SENDS:
        got, err = requests_of(page, keys, build)
        if got == want:
            print(f'ok    {name}')
            continue
        bad += 1
        print(f'FAIL  {name}  (keys {keys})' + (f': {err}' if err else ''))
        for w in want:
            print(f'        want |{w}|')
        for g in got or []:
            print(f'        got  |{g}|')
    n = len(CASES) + len(SENDS)
    print(f'{n - bad}/{n} cases pass')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
