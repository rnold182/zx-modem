; net.asm - Z80 side of the tape-port modem link (docs/link-protocol.md).
;
; A request is one tape block saved with flag 0x80; a response is one or more
; pairs of a 10-byte header block (0x90) and a data block (0x91), loaded with
; the ROM's own LD-BYTES. Knows nothing about what the bytes mean.
;
; The ROM routines are entered just after they push SA/LD-RET, the exit that
; turns SPACE into the BASIC error "D BREAK - CONT repeats". We push our own
; exit instead (link_tape_ret), so SPACE becomes an error code and the calling
; program keeps running. Addresses checked against the 48K ROM disassembly.
;
; Short request pilot (2026-12-14): the ROM's SA-BYTES plays a 2 s pilot
; for a flag >= 0x80 (3224 pulses), long enough for a ROM loader, which
; waits ~1 s before it listens. The modem's decoder needs only 64 pulses
; (components/tape/tape_dec.c PILOT_NEEDED), so link_request enters SA-BYTES
; after its pilot setup (SA-FLAG) with 1024 pulses, ~0.63 s, ~1.35 s less
; for every request. Not shorter: after a reply the modem listens again only
; after its last block's pause and an echo guard, up to 0.3 s (firmware
; 0.12; esp32/main/link.c ECHO_GUARD_MS), and a program may send its next
; request at once; the rest of the pilot is still 0.3 s.
;
; Fast replies (M9b): with link_fast set (the menu sets it for firmware 0.10
; and later), requests go with flag 0x81 and the modem answers at four times
; the ROM's speed, loaded by turbo.asm. If a fast reply doesn't load, the
; modem is asked for it again at ROM speed (system R): it resends what it
; sent, without fetching again, so a form is never sent twice.

ROM_SA_FLAG		equ	0x04D0	; SA-BYTES after it sets the pilot length in HL:
					;   A flag, IX, DE, HL pilot, SA/LD-RET pushed
ROM_LD_BYTES_NORET	equ	0x0562	; LD-BYTES after PUSH SA/LD-RET: set up as at 0556
LINK_BORDCR		equ	23624	; system variable: border colour * 8

LINK_ERR_HEADER		equ	1	; tape error in a header block
LINK_ERR_BREAK		equ	2	; SPACE pressed
LINK_ERR_TOO_LONG	equ	3	; response longer than the buffer
LINK_ERR_DATA		equ	4	; tape error in a data block

; The including program defines link_header: ds 10 (the last response
; header; the menu keeps it at a fixed address for apps).

LINK_PILOT		equ	0x0300	; SA-BYTES: L pilot pulses, then 256 more for
					;   each H down to 0: L=0 counts 256, so 1024
LINK_QUIET_HI		equ	59	; link_quiet: ~0.25 s of 58 T-state samples / 256

link_rx_ptr:	dw	0
link_rx_left:	dw	0
link_rx_count:	dw	0
link_rx_buf:	dw	0
link_rx_size:	dw	0
link_fast:	db	0		; 1: ask for fast replies (flag 0x81)
link_mode:	db	0		; 1: this reply is loaded fast
link_req_resend: db	0x00,'R'

; The loader's parameters for the modem's fast replies (four times the ROM's
; speed; esp32/main/link.c s_fast_timing): host/turbo/turbotest --speeds 4.
link_fast_params:
	db	0x01,0xDE,0xEB,0xE0,0xEC,0xF2,0xDE,0xE1,0xE8

; link_set_fast: A = 1 to ask for fast replies from now on, 0 not to.
link_set_fast:
	ld	(link_fast),a
	ld	hl,link_fast_params
	jp	turbo_setup

; link_request: save the request at HL, BC bytes long, as one block; flag
; 0x81 (reply fast) when link_fast is set, else 0x80.
link_request:
	ld	a,(link_fast)
	or	a
	ld	a,0x80
	jr	z,link_request_flag
	inc	a
; link_request_flag: the same with flag A.
link_request_flag:
	push	hl
	pop	ix
	ld	d,b
	ld	e,c
	ld	hl,link_tape_ret
	push	hl
	ld	hl,LINK_PILOT
	jp	ROM_SA_FLAG

; link_load_block: load DE bytes to IX, expecting flag A. Carry set = OK.
; Fast (turbo.asm) when link_mode is set, else the ROM's LD-BYTES.
link_load_block:
	push	af
	ld	a,(link_mode)
	or	a
	jr	z,.rom
	pop	af
	jp	turbo_load
.rom:
	pop	af
	scf				; carry set = LOAD, not VERIFY
	inc	d			; the same set-up LD-BYTES does at 0556
	ex	af,af'
	dec	d
	di
	ld	a,0x0F			; border white, MIC off
	out	(0xFE),a
	ld	hl,link_tape_ret
	push	hl
	jp	ROM_LD_BYTES_NORET

; Shared exit of both ROM routines: what SA/LD-RET does, minus the BREAK error.
link_tape_ret:
	push	af			; keep the ROM's carry flag
	ld	a,(LINK_BORDCR)
	and	0x38
	rrca
	rrca
	rrca
	out	(0xFE),a
	pop	af
	ei
	ret

; link_receive: load a response into IX, at most DE bytes.
; Out: carry set, A = response type, BC = bytes received; or carry clear,
; A = LINK_ERR_*.
link_receive:
	ld	(link_rx_buf),ix
	ld	(link_rx_size),de
	ld	a,(link_fast)
	ld	(link_mode),a
.again:
	ld	hl,(link_rx_buf)
	ld	(link_rx_ptr),hl
	ld	hl,(link_rx_size)
	ld	(link_rx_left),hl
	ld	hl,0
	ld	(link_rx_count),hl
.next:
	ld	ix,link_header
	ld	de,10
	ld	a,0x90
	call	link_load_block
	ld	b,LINK_ERR_HEADER
	jr	nc,.fail
	ld	de,(link_header+2)	; chunk_len
	ld	a,d
	or	e
	jr	z,.chunk_done
	ld	hl,(link_rx_left)
	or	a
	sbc	hl,de
	ld	b,LINK_ERR_TOO_LONG
	jr	c,.fail
	ld	(link_rx_left),hl
	ld	ix,(link_rx_ptr)
	push	de
	ld	a,0x91
	call	link_load_block
	pop	de
	ld	b,LINK_ERR_DATA
	jr	nc,.fail
	ld	hl,(link_rx_ptr)
	add	hl,de
	ld	(link_rx_ptr),hl
	ld	hl,(link_rx_count)
	add	hl,de
	ld	(link_rx_count),hl
.chunk_done:
	ld	a,(link_header+1)	; bit 0: final chunk
	rra
	jr	nc,.next
	ld	bc,(link_rx_count)
	ld	a,(link_header)
	scf
	ret
.fail:
	ld	a,0x7F			; SPACE still held? Then it was a BREAK.
	in	a,(0xFE)
	rra
	ld	a,b
	jr	c,.code
	ld	a,LINK_ERR_BREAK
.code:
	ld	c,a			; a fast reply that didn't load: again,
	ld	a,(link_mode)		;   at ROM speed
	or	a
	ld	a,c
	jr	z,.err
	cp	LINK_ERR_HEADER
	jr	z,.resend
	cp	LINK_ERR_DATA
	jr	nz,.err
.resend:
	xor	a
	ld	(link_mode),a
	call	link_quiet		; the modem may still be sending
	ld	hl,link_req_resend
	ld	bc,2
	ld	a,0x80
	call	link_request_flag
	jp	.again
.err:
	or	a			; carry clear = error
	ret

; link_quiet: wait until the EAR bit has been still for ~0.25 s (longer than
; the modem's pauses between blocks), so a request isn't sent while the
; modem still sends and can't hear it.
link_quiet:
	di
	in	a,(0xFE)
	and	0x40
	ld	e,a
.reset:
	ld	hl,0
.l:
	in	a,(0xFE)		; 11
	and	0x40			; 7
	cp	e			; 4
	jr	nz,.edge		; 7
	inc	hl			; 6
	ld	a,h			; 4
	cp	LINK_QUIET_HI		; 7
	jr	c,.l			; 12 -> 58
	ei
	ret
.edge:
	ld	e,a
	jr	.reset
