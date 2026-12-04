# Link Speed Test (app 4)

How fast can the modem send to this Spectrum? Part of M9 (the fast loader);
this is step M9a, measuring. Start it from the ZX MODEM menu.

Round after round, for each speed in `speeds.inc` (1× is the ROM's own
timing, 4× is four times as fast), the app asks the modem for a 1 KB test
block with that speed's pulse lengths (system `T`, `docs/link-protocol.md`
§6.1), loads it with `zx/lib/turbo.asm` set up for that speed, and checks
every byte. Each row counts the blocks that arrived right (OK) and wrong
(BAD); "Last" says how the last one went:

| Last | Meaning |
|---|---|
| `ok` | every byte right |
| `BAD` | a tape error: a pulse too long or short, or a wrong checksum |
| `none` | no pilot heard (an old modem without `T` answers at ROM speed) |
| `diff` | the checksum was right but the bytes weren't the test pattern |

SPACE stops; any key then goes back to the menu. Leave it running for a
while: a speed is only good if it stays at 0 BAD.

## Files

| File | What |
|---|---|
| `linktest.asm` | the app |
| `speeds.inc` | the speeds: the modem's pulse lengths and the loader's parameters. Made by `host/turbo/turbotest --write`; don't edit |
| `../../zx/lib/turbo.asm` | the loader: the ROM's `LD-BYTES` with its timing as parameters |

## Testing without a Spectrum

`build/host/turbotest` runs `zx/lib/turbo.asm` in an emulated Z80, fed with
the modem's pulses on the EAR bit, with the 48K's I/O contention and random
jitter:

```
build/host/turbotest --build build --speeds 1,2,3,3.5,4,4.5,5
build/host/turbotest --build build --speeds 1,2,3,3.5,4,4.5 --write apps/linktest/speeds.inc
build/host/turbotest --build build --app 3
```

The first prints, per speed, whether it loads, how far all pulses may
stretch or shrink, and how unequal a pulse pair's two halves may be. The
last runs the whole app (the ROM, the menu, this app; the harness plays the
modem) for 3 rounds, then checks that SPACE stops it (`--stretch 0.87`
distorts the pulses, `--dump FILE` saves the screen).

In the emulator the loader works up to 4.5×; at 5× the work between two
bytes takes longer than a short bit. The real limit is the 48K's EAR input,
which this app measures.
