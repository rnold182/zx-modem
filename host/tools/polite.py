"""polite.py - every web request the host tools make (tapetest, snapsurvey,
zxdbtest), kept polite to the sites that serve them.

Why: in December 2026 bursts of test downloads (tapetest --fetch 50, then
the snapshot survey: over a hundred zips in a few minutes, no pause) got
this connection blocked by spectrumcomputing.co.uk. These are volunteer-run
sites; the modem itself fetches one game at a time, as a person would, and
the tools must not look like a scraper either.

The rules:
- one request at a time, with a pause before each request to a host:
  GAP_FILES for spectrumcomputing.co.uk (the files), GAP_API for
  api.zxinfo.dk (ZXDB's search and entries), GAP_OTHER for anything else;
- at most max_files downloads from the file host in one run (MAX_FILES;
  a tool's --max-files raises it, and says how long that will take);
- no retries: a host that doesn't answer, or answers 403, 429 or 5xx,
  stops the run at once (Stop), so a block is never hammered;
- the callers cache what they fetched (build/), so a test runs offline the
  second time.

Python's urllib rejects the API's certificate chain on Windows, so curl
fetches.
"""
import subprocess
import sys
import time
from urllib.parse import urlsplit

FILE_HOST = 'spectrumcomputing.co.uk'
API_HOST = 'api.zxinfo.dk'
GAP_FILES = 10.0                            # seconds before each file download
GAP_API = 1.0
GAP_OTHER = 2.0
MAX_FILES = 10                              # file downloads per run
AGENT = 'zx-modem-tools (hobby test tool, one request at a time)'

max_files = MAX_FILES
_last = {}                                  # host -> time of the last request
_files = 0


class Stop(Exception):
    """The host refused or didn't answer: the run must end."""


def gap(host):
    return GAP_FILES if host == FILE_HOST else GAP_API if host == API_HOST else GAP_OTHER


def allow_files(n, why=''):
    """Raises the cap to n file downloads for this run (a tool's --max-files)
    and says how long they take at the least."""
    global max_files
    max_files = n
    print(f'polite: up to {n} file(s) from {FILE_HOST}, one per {GAP_FILES:.0f} s '
          f'(at least {n * GAP_FILES / 60:.0f} min){why}', file=sys.stderr)


def get(url, path=None):
    """Fetches url (into path, or into memory). Returns (status, body):
    body is the bytes (None with a path). Raises Stop if the host refused or
    didn't answer, or if the run's file cap is reached."""
    global _files
    host = urlsplit(url).hostname or ''
    if host.endswith(FILE_HOST):
        host = FILE_HOST
        if _files >= max_files:
            raise Stop(f'{max_files} file(s) from {FILE_HOST} this run: the cap '
                       f'(--max-files N raises it; please keep it small)')
        _files += 1
    wait = _last.get(host, 0) + gap(host) - time.monotonic()
    if wait > 0:
        time.sleep(wait)
    cmd = ['curl', '-s', '-L', '-m', '60', '-A', AGENT, '-w', '%{http_code}']
    cmd += ['-o', path] if path else ['-o', '-']
    r = subprocess.run(cmd + [url], capture_output=True, check=False)
    _last[host] = time.monotonic()
    out = r.stdout
    code = out[-3:].decode('ascii', 'replace') if len(out) >= 3 else '000'
    body = None if path else out[:-3]
    status = int(code) if code.isdigit() else 0
    if r.returncode or status == 0:
        raise Stop(f'{host} did not answer (curl exit {r.returncode}): stopping, no retries. '
                   f'If it is blocking this connection, ask its admins; do not work around it')
    if status in (403, 429) or status >= 500:
        raise Stop(f'{host} says HTTP {status}: stopping, no retries')
    return status, body


def run(main):
    """Runs a tool's main(), ending it cleanly on Stop."""
    try:
        return main()
    except Stop as ex:
        print(f'polite: {ex}', file=sys.stderr)
        return 2
