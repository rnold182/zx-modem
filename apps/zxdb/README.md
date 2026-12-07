# ZXDB Loader (app 3)

Find a game in [ZXDB](https://zxinfo.dk/) and load it from the menu,
straight into the Spectrum, as if it came from a tape. Start it from the
ZX MODEM menu.

The modem's tape service (`0x05`, `docs/link-protocol.md` §6.5) does the
heavy part: it fetches the tape image (usually a zipped `.tzx` on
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
| Z2 | a ZXDB service on the modem: search and an entry's files as short records | planned |
| Z3 | search, results and details screens | planned |
| Z4 | loading from the details screen | planned |
| Z5 | snapshots (`.z80`, `.sna`) through the fast loader | maybe |

Titles whose rights holders refused distribution ("Distribution denied")
will be listed but not offered for loading.

## Using it (Z1)

Type the address of a `.tap`, `.tzx` or `.zip` (up to 63 characters; a
path starting with `/` is on spectrumcomputing.co.uk), ENTER. The app shows
the file's name, its kind, block count and playing time. ENTER loads it:
the screen clears and the ROM's `LOAD ""` takes over, as on a 48K just
switched on.

- **Multi-load games** stop the tape where the game asks you to ("stop the
  tape"): the modem's LED blinks cyan, and PLAY on the modem goes on.
- **CAPS+1** goes back: from the details to the address, from the address
  to the menu.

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
