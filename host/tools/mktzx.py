#!/usr/bin/env python3
"""mktzx.py - the fast start as a .tzx, for trying it in an emulator (Fuse).

    mktzx.py zxboot.tap zxmenu.bin zxboot-fast.tzx

The modem's PLAY button sends zxboot.tap at ROM speed, then the menu's code
as one block with flag 0xFF at the fast replies' timing (esp32/main/link.c,
docs/link-protocol.md 2.1). A .tap can't hold that block, so this writes a
TZX 1.20: the loader's blocks as standard-speed blocks (ID 0x10), the menu
as a turbo block (ID 0x11).

Why this works: a TZX turbo block names every pulse length, so an emulator
plays the block exactly as the modem does; with its tape traps off (Fuse:
Options > Media, untick "Tape traps") it is loaded by zx/boot's own loader.
"""
import struct
import sys

# The modem's fast timing (T-states; esp32/main/link.c s_fast_timing).
PILOT, SYNC1, SYNC2, ZERO, ONE, PILOTS, PAUSE_MS = 542, 167, 184, 214, 428, 256, 50
BOOT_PAUSE_MS = 500


def tap_blocks(data):
    i = 0
    while i + 2 <= len(data):
        n = data[i] | data[i + 1] << 8
        yield data[i + 2:i + 2 + n]
        i += 2 + n


def block(flag, payload):
    x = flag
    for b in payload:
        x ^= b
    return bytes([flag]) + payload + bytes([x])


def main(argv):
    if len(argv) != 4:
        sys.exit(__doc__)
    tap = open(argv[1], 'rb').read()
    code = open(argv[2], 'rb').read()
    out = bytearray(b'ZXTape!\x1a\x01\x14')
    for b in tap_blocks(tap):
        out += b'\x10' + struct.pack('<HH', BOOT_PAUSE_MS, len(b)) + b
    fast = block(0xFF, code)
    out += b'\x11' + struct.pack('<HHHHHHBH', PILOT, SYNC1, SYNC2, ZERO, ONE, PILOTS, 8, PAUSE_MS)
    out += struct.pack('<I', len(fast))[:3] + fast
    open(argv[3], 'wb').write(out)
    print(f'{argv[3]}: {len(out)} bytes ({len(code)}-byte menu, fast)')


if __name__ == '__main__':
    main(sys.argv)
