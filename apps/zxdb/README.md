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
real tape. A 48K snapshot (`.z80`, `.sna`) loads too, through a small
loader the modem places in the snapshot's own memory (Z5, below).

## Steps

| Step | What | State |
|---|---|---|
| Z0 | the ZXDB API (v5): search, entries, files | checked 2026-12-07 |
| Z1 | tape service and TZX player; this app loads a tape from an address | done (on the 48K: Ant Attack) |
| Z2 | a ZXDB service on the modem: search and an entry's files as short records | built (service `0x06`, `docs/link-protocol.md` 6.6) |
| Z3 | search, results and details screens | built (emulator) |
| Z4 | loading from the details screen | built (emulator) |
| Z5 | snapshots (`.z80`, `.sna`) through the fast loader | built (emulator; firmware 0.13); Z5a survey below |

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
3. **Details:** the title, publisher, machine and genre, and its files
   (up to 12): tapes (`TAP`, `TZX`), then snapshots (`Z80`, `SNA`), each
   with the release's year and publisher and the size. The chosen file's
   comment (or its name) is under the list. 6/7 choose, ENTER fetches it.
4. **Tape:** the file's name, kind, block count and playing time. ENTER
   loads it: the screen clears and the ROM's `LOAD ""` takes over, as on a
   48K just switched on. **A snapshot** says `48K snapshot` and its loading
   time (about 1:10); ENTER loads it straight into memory, the game's
   screen first, and the game goes on where the snapshot was taken. The
   border turns red if a block didn't load: the loader asks again by
   itself. 128K snapshots, and the few 48K ones too full for the loader,
   are refused when fetched.

- **An address** typed instead of a search (a path starting with `/` is
  on spectrumcomputing.co.uk, or a whole `http...` address, up to 63
  characters) goes straight to step 4.
- **Multi-load games** stop the tape where the game asks you to ("stop the
  tape"): the modem's LED blinks cyan, and PLAY on the modem goes on.
- **CAPS+1** goes back one step; from the search, to the menu. Going back
  needs no request: the results page and the title are kept.

**Memory:** the results page is kept in the menu's spare area (0x9000,
1 KB); each reply lands after the app's code (3.4 KB), and a title is kept
after that (3 KB).

## Z5: loading a snapshot

A snapshot is memory and registers, not a tape: no loader of its own, and
nowhere free to put one (all 48 KB are the game's). How it loads:

1. **The modem** (tape `L`, `components/snap`) reads it into a 48K RAM
   image and finds **E**, the longest run of one byte value at 0x8000 or
   above (below, the ULA would slow the loader down), and **T**, the 36
   bytes just under the game's stack pointer (free: the next interrupt
   would overwrite them).
2. **The app** asks for the stub (tape `S`): `zx/snap/stub.asm`, 404 bytes
   with its stack, relocated for E, its record holding the registers. A
   jumper in the printer buffer moves it to E (which may be where the app
   itself is) and runs it.
3. **The stub** sends tape `M` itself and loads two blocks with the fast
   loader (`zx/lib/turbo.asm`, its 4x timing assembled in, interrupts
   kept off): 0x4000 up to E, then everything after E. T arrives holding
   the last code. A block that doesn't load: red border, and once the
   modem has finished playing (it doesn't listen meanwhile), `M` again.
4. It sets I, the interrupt mode, the border, the second register set, IX
   and IY, and jumps to T, which fills E with its byte again, sets R, BC,
   DE, HL, SP and AF, enables interrupts if the game had them, and returns
   to the game's PC. Every byte of RAM is the snapshot's, except T.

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

`python host/tools/tapetest.py --fetch N` downloads "Available" 48K games
(through `host/tools/polite.py`: one per 10 s, at most 10 a run; an early
burst of 50 got this connection blocked by the file host) and loads each in
an emulated 48K through the player; `--launch` does
it the app's way (fast start, menu, `start_load`). Both pass for all 50.

`turbotest --zxdb "SCRIPT"` runs the app on the real ROM and menu in an
emulated 48K and plays the modem: zxdb `S` and `E` are answered from the
API replies `zxdbtest.py` saved (`build/zxdbjson/`, through the firmware's
own record builders), tape `L` with a made-up tape. The script presses keys
(`t:jet_set` types, `_` = space; `ENTER`, `C1` = CAPS+1, `6`, `7`, `N`,
`M`) and `SHOT` prints the screen as text; after tape `P` it checks that
`LOAD ""` starts. For example:

    build/host/turbotest --zxdb "t:jet_set ENTER SHOT ENTER SHOT 6 ENTER SHOT ENTER"

`turbotest --snap FILE [--damage]` loads a snapshot through the stub on
the emulated 48K (the modem's planning and blocks from `components/snap`)
and checks that the game's PC is reached with every register and every RAM
byte (but T) as in the file; `--damage` spoils the first try at block 0,
so the stub must wait for the modem to finish block 1 and ask again (the
test's modem, like the real one, doesn't hear a request while it plays). All 44 48K snapshots of the Z5a survey with
room for the stub pass (`build/snaps/`, unpacked from the survey's zips);
6 have no run long enough above 0x8000 and are refused. In the app's
`--zxdb` test a snapshot file is answered from the survey too:

    build/host/turbotest --zxdb "t:backgammon ENTER 6 6 6 6 6 6 6 6 ENTER 6 ENTER ENTER"

`python host/tools/zxdbtest.py [query ...]` checks the zxdb service's
records (`components/zxdb`, run on the PC as `zxdbdump`) against live ZXDB
replies read by Python's json module: search pages 0 and 1 and every
result's entry, for a few queries. `test_zxdb` (ctest) covers the JSON
walker and the records offline.

### Z5a: the snapshot survey (2026-12-14)

`python host/tools/snapsurvey.py [--entries N] [--snaps M]` samples random
ZXDB ids, counts the 48K titles with tapes and/or snapshots, and reads the
snapshots the way the planned Z5 loader would: the longest run of one byte
value in RAM (where the ~350-byte loader stub would run) and 32 bytes below
the game's SP (the last code). Results for 1000 ids (seed 1):

| 48K software titles | 688 |
|---|---|
| tape only | 425 (62%) |
| tape and snapshot | 39 (6%) |
| snapshot only | 26 (4%) |
| neither (no copy, denied, other files) | 198 (29%) |

65 snapshots read: 50 are 48K and every one has room for the stub (the
shortest longest run is 461 bytes, the median 9.6 KB) and below its SP; 14
are 128K snapshots (refused); 1 failed to download. Of the snapshot-only
titles, 21 of 26 had a loadable 48K snapshot: Z5 would add about 5% to the
titles the loader can load.

(Z5 as built is stricter than this survey: the stub must run at 0x8000 or
above, where the ULA doesn't slow it down. With that, 44 of the 50 48K
snapshots have room; the stub is 404 bytes, the tail 36.)
