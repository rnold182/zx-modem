# ZX Modem Link Protocol 1

The standard for talking to the ZX MODEM: an ESP32 connected to an
unmodified ZX Spectrum through its EAR and MIC sockets. This file is
authoritative; `CLAUDE.md` §7 is only a summary. The Spectrum-side
programming interface (the API table apps call, and the BASIC entry points)
is in [`app-api.md`](app-api.md).

- **Protocol version:** 1. It is sent in every response header (§5.1) and
  in the `info` reply (§6.1).
- **Status:** in use since firmware 0.2. Sections marked *(planned)* are not
  implemented yet.
- **Terms:** the *modem* is the ESP32 firmware. A *client* is a Spectrum
  program that uses it: the ZX MODEM menu, an app, a BASIC program. A
  *service* is a group of commands with a number (§4).

## 1. Overview

The modem and the Spectrum use the standard ROM tape signal in both
directions, so the Spectrum needs no audio code of its own: it saves
requests with the ROM's `SA-BYTES` and loads responses with `LD-BYTES`.

The link is **half-duplex and request driven**. The client always speaks
first; the modem answers each request with exactly one response, then
listens again. The link layer knows nothing about what the bytes mean: each
request names a service and a command, and services are free to define
their own data.

## 2. Physical layer (tape signal)

### 2.1 Timing

Standard ROM timing, in T-states at 3.5 MHz (1 T = 0.2857 us):

| Element | T-states |
|---|---|
| pilot pulse | 2168 |
| sync 1 / sync 2 | 667 / 735 |
| bit 0 / bit 1 (each of two pulses) | 855 / 1710 |

Pilot length:

| Who sends | Pilot pulses | Why |
|---|---|---|
| client (the menu's `link_request`) | 1024 (~0.63 s) | see below |
| modem responses | 3223 (~2 s) | see below |
| modem bootstrap tape (PLAY held 2-5 s) | ROM standard (8063 / 3223) | a plain `LOAD ""` |
| modem fast start (PLAY) | 3223 for every ROM-speed block, then 256 | see below |

Responses can't use a shorter pilot: after the first edge, `LD-BYTES` waits
almost 1 s on purpose (`LD-WAIT`, ROM 0571), then needs 256 pairs of pilot
pulses (~0.32 s). A pilot under ~2200 pulses is over before the ROM starts
listening. Only a client's own loader can shorten it: fast replies.

Requests can: the modem's decoder believes a sync after 64 pilot pulses
(`components/tape/tape_dec.c`). The menu's `link_request` (since
2026-12-14) enters the ROM's `SA-BYTES` after its pilot setup (`SA-FLAG`,
ROM 04D0) with 1024 pulses instead of the ROM's 3224, ~1.35 s less for
every request. A client may send its next request as soon as a reply has
loaded, so a modem must listen again within 0.3 s of its last block's
end (pause included; firmware 0.12: 200 or 50 ms of pause, then a 100 ms
echo guard), and accept a pilot of 64 pulses. A client using `SA-BYTES`
itself (2 s of pilot) still works.

**Fast replies** (firmware 0.10): a request with flag `0x81` gets its
response at four times the ROM's speed, for a client with its own loader
(the menu's `zx/lib/turbo.asm`, set up for exactly these):

| Element | T-states |
|---|---|
| pilot pulse | 542 |
| sync 1 / sync 2 | 167 / 184 |
| bit 0 / bit 1 (each of two pulses) | 214 / 428 |
| pilot | 256 pulses (~0.04 s) |
| silence after each block | 50 ms |

5452 bit/s on average, the ROM's 1365. Ask for them only from firmware 0.10
on (the `info` reply's version): older firmware ignores a `0x81` block. If
a fast response doesn't load, ask for it again at ROM speed with system `R`
(§6.1) once the modem has gone quiet (~0.25 s without an edge); don't repeat
the request, which would fetch again (and send a form twice).

**The fast start** (firmware 0.11): PLAY sends `zxboot.tap` at ROM speed
(header pilot 3223 too: the ROM is already waiting after `LOAD ""`; 0.5 s
after each block), a BASIC program that copies its own turbo loader above
RAMTOP. Then the menu's code (`zxmenu.bin`, loaded at 0x8000) as one block
with flag `0xFF` at the fast timing above. If it doesn't load, the
Spectrum says "Press PLAY again" and waits for it again; SPACE stops.
Holding PLAY 2-5 s sends the old ROM-speed tape (`zxmenu.tap`) instead.

Polarity doesn't matter; both sides time the gaps between edges.

### 2.2 Block format

`flag, payload..., checksum`: the checksum is the XOR of all preceding
bytes; bits go MSB first, two pulses per bit. The receiver must know the
length in advance (`LD-BYTES` does), which is why every response starts
with a fixed-size header block (§5).

### 2.3 Gaps and turnaround

- The modem treats **20 ms without an edge** as the end of a block.
- After a request the client calls `LD-BYTES` at once; it waits as long as
  needed for the response's pilot (SPACE aborts).
- The modem leaves **200 ms** of silence after each block it sends, so the
  client can look at a header before the next pilot starts.
- The modem ignores its receiver while it transmits, plus 300 ms: on a 48K,
  EAR and MIC share a ULA pin, so its own signal echoes back on MIC.

## 3. Packet flags

| Flag | Direction | Meaning |
|---|---|---|
| `0x00` / `0xFF` | modem -> Spectrum | ROM header/data (bootstrap tape and fast start only) |
| `0x80` | client -> modem | request |
| `0x81` | client -> modem | request; respond fast (§2.1, firmware 0.10) |
| `0x90` | modem -> client | response header (10 bytes) |
| `0x91` | modem -> client | response data chunk |

Other flags from the Spectrum (a normal `SAVE`) are not requests; the modem
only logs them. Flags `0x82`-`0x8F` and `0x92`-`0x9F` are reserved.

## 4. Registry

New numbers are added here, in the same change that implements them.

### 4.1 Services

| Service | Name | Defined in |
|---|---|---|
| `0x00` | system: status, Wi-Fi, apps | §6.1 |
| `0x01` | http: web requests for clients with their own rules (zx-vvv) | §6.4 |
| `0x02` | files: tape library, SAVE storage | *(reserved)* |
| `0x03` | basic: plain web fetch | §6.2 |
| `0x04` | at: Zimodem-style AT commands | §6.3 *(planned)* |
| `0x05` | tape: fetch a tape image and play it | §6.5 |
| `0x06` | zxdb: search ZXDB, the Spectrum software database | §6.6 |
| `0x07`-`0x3F` | more services, for apps | assigned here |
| `0x40`-`0x7F` | experimental / private | never assigned; may clash |
| `0x80`-`0xFF` | reserved | |

An app that needs its own modem-side code gets a service number from the
`0x07`-`0x3F` range, and documents its commands in its own folder.

### 4.2 Response types (header byte 0)

| Type | Name | Used by |
|---|---|---|
| 0 | body | basic `F`, http `G` |
| 1 | error: data is a short ASCII message | all |
| 2 | reserved (once planned for stylesheets; never used) | |
| 3 | url-info: the final URL and content type | http `G` |
| 4 | netlist | system `L`, `F` |
| 5 | wifi | system `J` |
| 6 | app code: header bytes 4-5 = load address | system `O` |
| 7 | info | system `V` |
| 8 | tape: a tape image is ready | tape `L` |
| 9 | zxdb list: a page of search results | zxdb `S` |
| 10 | zxdb entry: one title and its tape files | zxdb `E` |
| 11 | snap: a snapshot's loader stub | tape `S` |
| 12-63 | reserved for this document | |
| 64-127 | defined by the service that sends them | |
| 128-255 | reserved | |

### 4.3 Apps

The modem lists its apps in the `info` reply (§6.1) and sends one with
system `O <id>`. Ids are permanent.

| Id | App | Folder |
|---|---|---|
| 1 | Wi-Fi Setup | `apps/wifisetup/` |
| 2 | zx-vvv (the 8TML browser) | `apps/zx-vvv/` |
| 3 | ZXDB Loader (games from ZXDB; once planned as the Tape Loader (LAN)) | `apps/zxdb/` |
| 4 | Link Speed Test | `apps/linktest/` |
| 5-127 | more apps | assigned here |

## 5. Framing

### 5.1 Requests (client -> modem)

One block, flag `0x80`, payload at most 4096 bytes (320 before firmware
0.9, 300 before 0.7; a form's data needs the room):

```
[service:1] [command:1] [arguments...]
```

The modem finds the end of the block from the silence after it, so there is
no length field. Commands are single ASCII letters by convention.

### 5.2 Responses (modem -> client)

One or more `header (0x90)` + `data (0x91)` pairs. The data block is left out
when its length is 0. Header (10 bytes):

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | response type (§4.2) |
| 1 | 1 | flags: bit 0 final chunk, bit 1 data cut short by the modem |
| 2 | 2 | chunk length (LE): the data block that follows, 0 = none |
| 4 | 2 | total length (LE, clamped to 65535); for type 6 the load address |
| 6 | 1 | chunk index, from 0 |
| 7 | 1 | protocol version (1) |
| 8 | 2 | HTTP status (LE) for web responses, else 0 |

### 5.3 Chunking

The modem chooses the chunk size; the client appends chunks until it sees
the final flag, so it must accept any chunk that fits its buffer. Every
block costs a ~2 s pilot (§2.1), so the modem sends every reply as one
chunk (firmware 0.7; 1024-byte chunks before). Smaller chunks would only
pay off with a re-send command for a chunk after a tape error *(not
planned until tape errors show up in use)*.

## 6. Services

### 6.1 System (0x00)

| Cmd | Args | Reply |
|---|---|---|
| `V` | none | `info` (type 7) |
| `L` | none | scan Wi-Fi: `netlist` (type 4), or `error` |
| `J` | see below | join Wi-Fi: `wifi` (type 5), or `error` with the reason |
| `F` | `[index]` | forget a saved network: `netlist` (the last scan, not rescanned), or `error` |
| `O` | `[app id]` | app code (type 6), or `error` (`No such app`, `Coming soon`) |
| `T` | see below | a test signal: one block, no header (firmware 0.9) |
| `R` | none | the last response again, at ROM speed (firmware 0.10): after a fast response didn't load. `error` `Nothing to resend` if there is none |

**`info` data (type 7):**

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | firmware version, major |
| 1 | 1 | firmware version, minor |
| 2 | 1 | protocol version (1) |
| 3 | 1 | Wi-Fi state: 0 not set up, 1 connecting, 2 connected |
| 4 | 4 | IPv4 address, first octet first (0.0.0.0 if none) |
| 8 | 1 | RSSI in dBm, signed (0 if not connected) |
| 9 | 1 | clock valid: 1 once NTP has set the time |
| 10 | 2 | year (LE) |
| 12 | 1 | month 1-12 |
| 13 | 1 | day 1-31 |
| 14 | 1 | hour 0-23 (local time) |
| 15 | 1 | minute |
| 16 | 1 | second |
| 17 | 1 | bits 0-2: day of week, 0 = Sunday; bit 7: connected at low transmit power (firmware 0.15) |
| 18 | 1 | SSID length n (0-32) |
| 19 | n | SSID, printable ASCII (other bytes become `?`) |
| 19+n | 1 | number of apps *(firmware 0.6+)* |
| ... | | per app: `[id][kind][flags][name length][name]`; kind 1 = runs at 0xA000 and returns, 2 = replaces the client program; flags bit 0 = available (else listed as coming soon); name up to 24 characters |

**`netlist` data (type 4):** up to 19 records, strongest first, one per
network name (hidden networks left out):

| Size | Field |
|---|---|
| 1 | RSSI in dBm, signed |
| 1 | auth mode (ESP-IDF `wifi_auth_mode_t`; 0 = open) |
| 1 | flags: bit 0 saved in the modem, bit 1 connected now |
| 1 | name length n |
| n | name, printable ASCII (other bytes become `?`) |

The modem keeps the real names and the order, for `J` and `F`.

**`J` arguments:**

- `[index] [password...]`: join entry `index` of the last `L` list.
- `[0xFF] [name...] [0x00] [password...]`: join a network by name (hidden).

The password runs to the end of the request, no terminator; empty for an
open network, and for a saved network (the modem uses the saved one). A join
takes up to ~15 s (the client waits in `LD-BYTES`). On success the network is
saved (up to 5, most recently used first) and the reply is `wifi` (type 5)
with data `[ip0][ip1][ip2][ip3]`. On failure the reply is `error` with one
of `Wrong password`, `No answer from router` (firmware 0.14), `Network not found`, `No IP address`,
`Could not connect`, `Scan again`, and the modem goes back to its saved
networks.

**`T` arguments** (a test signal, for measuring how fast a client's loader
can go): `[zero:2] [one:2] [pilot:2] [sync1:2] [sync2:2] [pilots:2] [len:2]
[seed]`, little-endian; pulse lengths in T-states (each at least 50), the
pilot's pulse count (at least 16), the length in bytes (1-8192). The reply
is one block, flag `0x91`, with no header block before it (the client knows
the length): `len` bytes of the test pattern, sent with those pulse lengths
and two pulses per bit as usual. The pattern: 16 bytes each of `0x00`,
`0xFF` and `0x55`, then an 8-bit LFSR started at `seed` (0 counts as 1):
each byte is the last shifted right once, XORed with `0xB8` if the bit
shifted out was 1. A bad `T` gets an `error` reply at ROM speed.

**Saved networks:** whenever it isn't connected, the modem scans and joins
the strongest saved network in range, and looks again every 10 s. A network
set in menuconfig is used only while nothing has ever been saved. Holding
PLAY for 5 s forgets all saved networks.

### 6.2 BASIC (0x03)

A plain web fetch for any program, with no 8TML rules.

| Cmd | Args | Reply |
|---|---|---|
| `F` | `[max:2 LE] [url...]` | `body` (type 0) or `error` |

- The URL may leave out the scheme (`host/path` means `http://host/path`);
  `https://` works (the modem does TLS).
- Redirects (301/302/303/307/308) are followed, up to 5. Timeout 30 s.
- The body comes back whatever the HTTP status, which is in the header. It
  is converted from UTF-8 to ASCII (`components/translit`) and cut to `max`
  bytes; header flag bit 1 says it was cut.
- `error` only when there is no answer at all: `No Wi-Fi`,
  `Could not connect`, `Timed out`, `Too many redirects`, `Bad address`,
  `No address`.

### 6.3 AT (0x04) *(planned)*

Familiar Hayes-style commands for BASIC programs, after
[Zimodem](https://github.com/bozimmerman/Zimodem) (Bo Zimmerman, Apache-2.0):
the request is `[0x04]['A'][command text]`, e.g. `ATI` or `AT&G"host/file"`,
and the reply is the command's text output (type 0) or `error`. Only the
command names and meanings follow Zimodem; the transport stays this
protocol's blocks, since a tape link can't carry Zimodem's continuous byte
stream.

### 6.4 HTTP (0x01)

A web client for programs that apply their own rules: the 8TML browser
zx-vvv uses it. The modem only does the transport: it doesn't resolve
relative addresses, add file names or look inside the body. Which types to
take, what to ask for and what an address means stay the client's decisions.

| Cmd | Args | Reply |
|---|---|---|
| `G` | `[flags] [max:2 LE] [url] 0 [accept] 0 [refuse]` | `url-info` (type 3), then `body` (type 0); or `error` |
| `C` | none | the rest of a page sent in two parts (firmware 0.13): `body` (type 0) |
| `P` | `[flags] [max:2 LE] [method] [url] 0 [accept] 0 [refuse] 0 [data]` | as `G` (firmware 0.9) |

**`G` arguments:**

- `flags`: bit 0 = convert the body from UTF-8 to ASCII
  (`components/translit`). Bit 1 = **one reply** (firmware 0.7+): a single
  `body` (type 0) whose data is `[final url] 0 [content type] 0 [body]`,
  instead of `url-info` then `body`. It saves two tape blocks (about 4 s
  of pilot); `max` then covers all of it. Bit 2 (with bit 1) = **two
  parts** (firmware 0.13): a page whose body is over 4096 bytes comes as a
  first `body` with the strings and the first 2048 page bytes, its header
  flag bit 0 (final) **clear**; the client can show what it has, then asks
  for the rest with `C`. A shorter page comes whole, as without the bit,
  and older firmware ignores it. Other bits 0.
- `max`: the most body bytes the client takes; a longer body is cut (header
  flag bit 1).
- `url`: an absolute `http://` or `https://` address, sent as it is. The
  client resolves relative links and leaves out any `#fragment`.
- `accept`: the `Accept` header to send; empty = no `Accept` header.
- `refuse`: content types to refuse, separated by spaces. One ending in `/`
  refuses every type that starts with it (`image/`); any other must match
  the whole type. Case and parameters (`; charset=...`) are ignored. Empty =
  take anything.

**`P` arguments** (send a form, firmware 0.9): `flags`, `max`, `url`, `accept`
and `refuse` as for `G`, plus:

- `method`: 0 = GET: the modem puts `data` after the address, with `?`, or
  with `&` if the address already has a query. 1 = POST: `data` is the body,
  sent with `Content-Type: application/x-www-form-urlencoded` and its
  `Content-Length`. Others: as 0.
- `data`: the rest of the request, sent as it is (the client has encoded
  it: `name=value` pairs joined with `&`, space as `+`, other bytes as
  `%XX`). It may be empty.

**`C`** (firmware 0.13): the rest of the page whose first part the last
`G` or `P` sent: one `body` (type 0, final) with the bytes after the first
part, the same HTTP status and the cut flag (bit 1) of the whole page. The
modem keeps the rest only until the next request: any other request but
system `R` forgets it, and `C` then gets error 8. So a client that wants
anything else first (zx-vvv's stylesheets) asks for the rest before it.

The replies are `G`'s. After a POST, a 301, 302 or 303 redirect is
followed with GET, as browsers do (firmware 0.9; 8TML 1 names only 303);
307 and 308 keep POST. A GET address longer than 4 KB is refused with
error 2.

**What the modem does:** it follows redirects (301, 302, 303, 307, 308; up to
5; a relative `Location` is resolved against the address that sent it),
then checks the final response's content type against `refuse` **before
reading the body**, so a refused body never goes on tape. The body comes
back whatever the HTTP status. Timeout 30 s.

**`url-info` data (type 3):** `[final url] 0 [content type]`: the address
after redirects, then the type in lower case without parameters (empty if
the server sent none). Its header carries the HTTP status, like the
`body` after it.

**`error` data:** `[code] [message]`, the code a byte from this table, then a
short ASCII message:

| Code | Message | When |
|---|---|---|
| 1 | `No Wi-Fi` | not connected |
| 2 | `Bad address` | not an absolute http/https address, or too long |
| 3 | `Could not connect` | DNS, TCP or TLS failed |
| 4 | `Timed out` | no answer in 30 s |
| 5 | `Too many redirects` | more than 5 in a row |
| 6 | the content type | refused by `refuse` |
| 7 | `Bad request` | arguments missing |
| 8 | `Page gone, reload` | `C` with no page part kept (firmware 0.13) |

For code 6 the header's `http_status` is the status the server answered
with (firmware 0.8 on; 0 before): a client can tell "this server sent an
HTML error page" (e.g. 404) from "this page is in a type I don't read"
(200). For the other codes it is 0.

### 6.5 Tape (0x05)

Firmware 0.12. Fetches a tape image from the web and plays it into EAR like
a tape deck, so a game loads with the ROM's `LOAD ""` (or its own loader)
exactly as from a real tape. The modem doesn't care where the address
comes from (the ZXDB Loader gets it from ZXDB).

| Cmd | Arguments | Reply |
|---|---|---|
| `L` | `url  ` | fetch a `.tap` or `.tzx`, or a `.zip` holding one (the first `.tzx`/`.tap` in it), and check that every block can be played (a snapshot: below). `tape` (type 8): `[format:1 1 tap, 2 tzx][blocks:2][seconds:2][stops:1] name` (the file's name, up to 32 characters); or `error` |
| `P` | none | play the tape fetched by `L` from the start. **No reply:** the tape itself starts ~1 s after the request; the client starts `LOAD ""` meanwhile (the ROM waits for it) |
| `S` | none | after `L` fetched a snapshot: its loader stub. `snap` (type 11): `[E:2]` then the stub's code, to be moved to address `E` and run there (with interrupts off); or `error` |
| `M` | none | the stub asks for the memory. **No reply:** two blocks with flag `0x92` follow ~0.2 s later at the fast replies' timing (§2.1): `0x4000` up to `E`, then from the stub's end up to `0xFFFF` (either may be empty) |

**Snapshots** (firmware 0.13, ZXDB Loader Z5): `L` also takes a 48K
`.z80` (versions 1-3) or `.sna`, zipped or not; `format` is 3, `blocks`
2, `stops` 0, and `seconds` how long `M`'s blocks play (about 70 for
48 KB). A snapshot can't be played as a tape: the machine's state (every
register, the interrupt mode, the border) has to be set as it was. So the
modem reads it into a 48K RAM image and plans (`components/snap`):

- **E**, where the stub runs: the longest run of one byte value at
  `0x8000` or above (below, the ULA slows code down while it draws the
  screen, and the fast loader's timing has only ~11% to spare), outside T.
  The stub (`zx/snap/stub.asm`, 404 bytes with its stack) is relocated
  there, its record filled in with the block addresses and the registers.
- **T**, the 36 bytes just below the game's stack pointer: free memory,
  which the game's next interrupt would overwrite anyway. The blocks carry
  the tail code there.

The client (`apps/zxdb`) moves the stub to E with a jumper in the printer
buffer (it may land on the client's own code) and jumps to it. The stub
sends `M` itself (flag `0x80`, the short request pilot), loads the two
blocks with the fast loader (`zx/lib/turbo.asm`, timing assembled in,
interrupts kept off). After a block that doesn't load it turns the border
red, waits until the modem has finished playing (0.3 s without an edge: the
modem doesn't listen while it plays) and sends `M` again. Then it sets I, the interrupt mode, the border,
the second register set, IX and IY, and jumps to T, which fills E with its
value again, sets R, BC, DE, HL, SP and AF, enables interrupts if the game
had them, and returns into the game. A snapshot without a run long enough
is refused at `L` (`No room for the loader`); 128K snapshots are refused
too. Without the `tapes` partition snapshots aren't taken.

- **Size:** up to 512 KB downloaded (a zip, or the image itself) and 512 KB
  unzipped, in the modem's 1 MB `tapes` flash partition (firmware 0.12:
  the download in its first half, the tape in its second; each new download
  overwrites the last). Without that partition (an older partition table)
  up to 32 KB downloaded and what fits in RAM.
- **TZX blocks played:** standard (0x10), turbo (0x11), pure tone (0x12),
  pulses (0x13), pure data (0x14), direct recording (0x15), pause and stop
  (0x20), groups (0x21/0x22), loops (0x24/0x25), stop if 48K (0x2A), signal
  level (0x2B), and the information blocks (skipped). Refused at `L`: CSW
  (0x18), generalized data (0x19), jumps and calls (0x23, 0x26, 0x27) and
  the deprecated 0x16, 0x17 and 0x40. A `.tap` plays at ROM timing with 1 s
  after each block.
- **`stops`:** the tape stops there (a "stop the tape" block: a multi-load
  game's next level). The modem's PLAY button goes on from the stop (its LED
  blinks cyan meanwhile).
- **`seconds`:** the playing time, without the waits at stops.

| Code | Message | When |
|---|---|---|
| 1-7 | as the http service (§6.4) | the fetch failed |
| 8 | `Not a tape`, `Not a zip file`, `No tape or snapshot in the zip`, `Server says HTTP 404` ... | not a tape image (header `http_status`: the server's status) |
| 9 | `Tape too big (N KB)`, `File too big`, `Out of memory` | more than the modem's memory holds |
| 10 | `TZX block 19 not supported` | a block this player can't play |
| 11 | `No tape loaded`, `No snapshot loaded` | `P` or `S` before a good `L` |
| 12 | `128K snapshot`, `Bad .z80 file`, `No room for the loader` ... | a snapshot this modem can't load |

### 6.6 ZXDB (0x06)

Firmware 0.12. Searches ZXDB, the Spectrum software database, through its
public API (api.zxinfo.dk v5), for the ZXDB Loader (app 3). The API answers
in JSON (about 17 KB for ten results); the modem reads it as it comes and
sends the Spectrum only the fields it shows, a few hundred bytes. Text is
7-bit ASCII (transliterated, as `F` and `G`); numbers are little-endian.

| Cmd | Arguments | Reply |
|---|---|---|
| `S` | `[page:1] text  ` | search software for a 16K or 48K machine (1-63 characters; `page` 0 = the first ten results). `zxdb list` (type 9), or `error` |
| `E` | `[id:3]` | one title and its files. `zxdb entry` (type 10), or `error` |

**`zxdb list` (type 9):** `[total:2][page:1][count:1]`, then `count` (0-10)
titles, each `[id:3][year:2][avail:1][tlen:1] title [plen:1] publisher`.
`total` is every match (65535 at most); the next page is `S` with `page+1`.

**`zxdb entry` (type 10):** a title as above, then `[mlen:1] machine`
(`48K`, `16K/48K`, ...) `[glen:1] genre [files:1]`, then `files` (0-12)
files, tapes first, then snapshots, each `[format:1 1 tap, 2 tzx, 3 z80,
4 sna][size:3][year:2][plen:1]
publisher [clen:1] comment [pathlen:1] path`. `year` and `publisher` are
those of the file's release (a re-release may differ from the original).
The path is on `https://spectrumcomputing.co.uk` (prefix it and give it
to tape `L`, §6.5).

- **Lengths:** titles up to 40 characters, publisher, machine, genre and
  comment up to 30, paths up to 160. `year` 0 = unknown.
- **`avail`:** 0 available, 1 distribution denied, 2 missing in action (no
  copy known), 3 never released, 4 anything else.
- **Denied titles list no files.** A title whose rights holders refused
  distribution is shown, marked, but never offered for loading; files from
  ZXDB's `denied` folder are never listed either.
- **Only loadable files** are listed: tapes (`.tap`, `.tzx`) and, from
  firmware 0.13, snapshots (`.z80`, `.sna`), zipped or not. Whether a
  snapshot is for a 48K shows only when tape `L` reads it.
- **Memory:** the JSON goes into the download half of the `tapes` flash
  partition (§6.5), so a search doesn't disturb a tape already loaded.
  Without that partition it goes into RAM, and a long reply may be cut
  (the titles that came are still sent).

| Code | Message | When |
|---|---|---|
| 3 | the fetch's message (`No Wi-Fi`, `Timeout` ...) | ZXDB couldn't be reached |
| 7 | `Bad request` | empty or over-long search text |
| 8 | `ZXDB says HTTP 500`, `Bad reply from ZXDB` | ZXDB failed or sent something else |
| 9 | `Not in ZXDB` | `E` for an id ZXDB doesn't have (HTTP 404) |

## 7. Compatibility rules

- **Within version 1** the modem may add services, commands, response types
  and apps, and may **append** fields to the end of a reply's data. Clients
  ignore data past the fields they know, and must check lengths before
  reading (e.g. the app list after the SSID only exists from firmware 0.6).
- A client that gets `error` "Unknown request" knows the command is missing.
- Changing the meaning or layout of an existing field needs version 2,
  carried in header byte 7 and the `info` reply.

## 8. Error handling

- A request the modem can't decode (bad checksum) gets no reply: the user
  presses SPACE and retries.
- `error` responses (type 1) carry a short ASCII message, meant for a
  status line (up to 31 characters). A service may start the data with a
  code byte 1-31 of its own (http does, §6.4); the message follows it.
- Unknown services or commands get `error` "Unknown request".
