# ZXDB Loader (app 3)

Find a game in [ZXDB](https://zxinfo.dk/) and load it from the menu,
straight into the Spectrum, as if it came from a tape. Start it from the
ZX MODEM menu.

The modem's zxdb service (`0x06`, `docs/link-protocol.md` §6.6) searches
ZXDB and sends the Spectrum short records instead of ZXDB's JSON. Its tape
service (`0x05`, §6.5) does the heavy part of loading: it fetches the tape image (usually a zipped `.tzx` on
spectrumcomputing.co.uk), unzips it, checks every block, and plays it into
EAR with its TZX player (`components/tape/tzx.c`). The app shows what was
found and, on ENTER, asks the modem to play it and starts the ROM's
`LOAD ""` itself, so the game loads with its own loader exactly as from a
real tape.

## Steps

| Step | What | State |
|---|---|---|
| Z0 | the ZXDB API (v5): search, entries, files | checked 2026-12-07 |
| Z1 | tape service and TZX player; this app loads a tape from an address | done (on the 48K: Ant Attack) |
| Z2 | a ZXDB service on the modem: search and an entry's files as short records | built (service `0x06`, `docs/link-protocol.md` 6.6) |
| Z3 | search, results and details screens | built (emulator) |
| Z4 | loading from the details screen | built (emulator) |
| Z5 | snapshots (`.z80`, `.sna`) through the fast loader | maybe |

Titles whose rights holders refused distribution ("Distribution denied")
are listed but not offered for loading: the zxdb service lists no files
for them.

## Using it

1. **Search:** type a few words of a title, ENTER. The search covers
   software for a 16K or 48K Spectrum.
2. **Results:** ten at a time, each with its year and publisher. Titles
   that can't be loaded are tagged: `DENIED` (the rights holders refused
   distribution), `MIA` (no copy known), `UNRELEASED`. 6/7 (or the cursor
   keys) choose, N/M turn the page, ENTER opens a title.
3. **Details:** the title, publisher, machine and genre, and its tape
   files (`.tap` or `.tzx`, up to 12): the release's year and publisher
   and the size. The chosen file's comment (or its name) is under the
   list. 6/7 choose, ENTER fetches it.
4. **Tape:** the file's name, kind, block count and playing time. ENTER
   loads it: the screen clears and the ROM's `LOAD ""` takes over, as on a
   48K just switched on.

- **An address** typed instead of a search (a path starting with `/` is
  on spectrumcomputing.co.uk, or a whole `http...` address, up to 63
  characters) goes straight to step 4.
- **Multi-load games** stop the tape where the game asks you to ("stop the
  tape"): the modem's LED blinks cyan, and PLAY on the modem goes on.
- **CAPS+1** goes back one step; from the search, to the menu. Going back
  needs no request: the results page and the title are kept.

**Memory:** the results page is kept in the menu's spare area (0x9000,
1 KB); each reply lands after the app's code (3 KB), and a title is kept
after that (3 KB).

## start_load: from the app into the ROM's LOAD ""

The app leaves the machine as a game expects to find it, then hands over to
the ROM's own main loop:

1. RAMTOP back to 65367 and the machine stack under it, as after power-on
   (the menu runs with `CLEAR 32767`; some loaders load over a low stack).
2. No program and no variables, as after `NEW` (the fast start's BASIC is
   still there; copy-protected loaders such as Chickin Chase's count on the
   addresses a fresh 48K has). The edit line becomes `LOAD ""`, the ROM's
   colours (black on white).
3. A small routine in the printer buffer clears free memory to zeros, as
   the ROM's RAM test leaves it (some loaders count on it: Double Dare
   jumps to 0x8000 to slide through zeros into its code). It clears the
   printer buffer too, itself included, through the ROM's own `LDIR; RET`
   (0x33C3), which returns into the main loop just after the editor
   (`LINE-SCAN`, 0x12B4), as if ENTER had been pressed on `LOAD ""`.

## Tests

`python host/tools/tapetest.py --fetch 50` downloads 50 "Available" 48K
games and loads each in an emulated 48K through the player; `--launch` does
it the app's way (fast start, menu, `start_load`). Both pass for all 50.

`turbotest --zxdb "SCRIPT"` runs the app on the real ROM and menu in an
emulated 48K and plays the modem: zxdb `S` and `E` are answered from the
API replies `zxdbtest.py` saved (`build/zxdbjson/`, through the firmware's
own record builders), tape `L` with a made-up tape. The script presses keys
(`t:jet_set` types, `_` = space; `ENTER`, `C1` = CAPS+1, `6`, `7`, `N`,
`M`) and `SHOT` prints the screen as text; after tape `P` it checks that
`LOAD ""` starts. For example:

    build/host/turbotest --zxdb "t:jet_set ENTER SHOT ENTER SHOT 6 ENTER SHOT ENTER"

`python host/tools/zxdbtest.py [query ...]` checks the zxdb service's
records (`components/zxdb`, run on the PC as `zxdbdump`) against live ZXDB
replies read by Python's json module: search pages 0 and 1 and every
result's entry, for a few queries. `test_zxdb` (ctest) covers the JSON
walker and the records offline.
