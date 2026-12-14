; stub.asm - the snapshot loader stub (tape service, ZXDB Loader Z5).
;
; Build: sjasmplus --inc=zx/lib zx/snap/stub.asm -> snapstub.bin
;
; The modem relocates this to E, a run of one byte value in the snapshot's
; RAM image (components/snap: snap_plan, snap_stub), and fills in its record;
; the client (the ZXDB Loader) moves it there and jumps to it. It runs with
; interrupts off, its stack inside E:
;  1. asks the modem for the memory (tape service M), sent through the ROM's
;     SA-BYTES with the link's short pilot, as link_request does;
;  2. loads the two memory blocks at four times the ROM's speed with the
;     menu's turbo loader (zx/lib/turbo.asm, here without its EI): 0x4000 up
;     to E (the screen first), then after E up to 0xFFFF. A block that
;     doesn't load: the border goes red, and once the modem is quiet (it
;     doesn't hear a request while it plays), back to 1;
;  3. sets I, IM, the border, the second register set, IX and IY, and jumps
;     to the tail below the game's SP (snap_tail), which refills E, sets the
;     rest and returns into the game.
;
; The package: the code at 0, its relocation table (sjasmplus: the offsets
; of every address to add E to), then a trailer of 8 bytes:
; [code length with the stack:2][relocations:2][record offset:2]["SN"].

	DEVICE ZXSPECTRUM48

	DEFINE	TB_STUB			; turbo.asm: no turbo_setup, no EI;
					; the fast timing, assembled in (net.asm
TB_V_DELAY	equ	0x01		;   link_fast_params; host/turbo/turbotest
TB_V_PILOT_LO	equ	0xDE		;   --speeds 4)
TB_V_PILOT_MIN	equ	0xEB
TB_V_PAIRS	equ	0xE0
TB_V_SYNC_LO	equ	0xEC
TB_V_SYNC_MAX	equ	0xF2
TB_V_BIT_LO	equ	0xDE
TB_V_BYTE_LO	equ	0xE1
TB_V_BIT_THR	equ	0xE8
TB_V_LIMIT	equ	0xFFFF		; wait up to ~3 min for a pilot
ROM_SA_FLAG	equ	0x04D0		; SA-BYTES after its pilot setup (net.asm)
REQ_PILOT	equ	0x0300		; 1024 pulses (net.asm LINK_PILOT)
SNAP_FLAG	equ	0x92		; the memory blocks' flag (snap.h)
QUIET		equ	19000		; 0.3 s of 55 T
STACK		equ	16		; (8 used: turbo_load's calls)

	org	0

	RELOCATE_START
stub:
	di
	ld	sp,stack_top
ask:
	ld	ix,req_mem		; 0x05 'M': the memory blocks, please
	ld	de,2
	ld	a,0x80
	ld	hl,blocks		; SA-BYTES returns there (not SA/LD-RET:
	push	hl			;   interrupts stay off)
	ld	hl,REQ_PILOT
	jp	ROM_SA_FLAG
blocks:
	ld	de,(r_len0)
	ld	a,d
	or	e
	jr	z,.second
	ld	ix,0x4000
	ld	a,SNAP_FLAG
	call	turbo_load
	jr	nc,failed
.second:
	ld	de,(r_len1)
	ld	a,d
	or	e
	jr	z,restore
	ld	ix,(r_start1)
	ld	a,SNAP_FLAG
	call	turbo_load
	jr	nc,failed
restore:
	ld	a,(r_i)
	ld	i,a
	ld	a,(r_im)
	or	a
	jr	nz,.im12
	im	0
	jr	.border
.im12:
	dec	a
	jr	nz,.im2
	im	1
	jr	.border
.im2:
	im	2
.border:
	ld	a,(r_border)
	out	(0xFE),a
	ld	hl,(r_af2)
	push	hl
	pop	af
	ex	af,af'
	exx
	ld	bc,(r_bc2)
	ld	de,(r_de2)
	ld	hl,(r_hl2)
	exx
	ld	ix,(r_ix)
	ld	iy,(r_iy)
	ld	hl,(r_tail)
	jp	(hl)
; A block that didn't load: red border, then wait for the modem to finish
; what it is playing (it doesn't listen meanwhile) before asking again:
; 0.3 s without an edge.
failed:
	ld	a,0x0A			; red (and MIC as the loader has it)
	out	(0xFE),a
.quiet:
	ld	hl,QUIET
	in	a,(0xFE)
	and	0x40
	ld	c,a
.wait:
	in	a,(0xFE)		; 55 T a round
	and	0x40
	cp	c
	jr	nz,.quiet		; an edge: start again
	dec	hl
	ld	a,h
	or	l
	jr	nz,.wait
	jp	ask

req_mem:
	db	0x05,'M'

	include	"turbo.asm"

; The record, filled in by the modem (components/snap snap_stub; 23 bytes).
record:
r_len0:		dw	0		; block 0: 0x4000, this long
r_start1:	dw	0		; block 1: from here
r_len1:		dw	0		;   this long
r_i:		db	0
r_im:		db	0
r_border:	db	0
r_af2:		dw	0
r_bc2:		dw	0
r_de2:		dw	0
r_hl2:		dw	0
r_ix:		dw	0
r_iy:		dw	0
r_tail:		dw	0
	ASSERT	$ - record == 23
		ds	STACK
stack_top:
	RELOCATE_END
code_end:
	RELOCATE_TABLE
	dw	code_end, relocate_count, record
	db	"SN"
pkg_end:
	SAVEBIN	"snapstub.bin", 0, pkg_end
