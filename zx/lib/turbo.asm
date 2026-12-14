; turbo.asm - a tape loader like the ROM's LD-BYTES (0556), with its timing
; set by a parameter record, so the modem can send faster than ROM speed
; (M9a: measuring how fast the link can go).
;
; turbo_setup: HL = a parameter record (TB_SIZE bytes, made by
;   host/turbo/turbotest from the modem's pulse lengths); patched into the
;   loader's code.
; turbo_load: IX = destination, DE = length, A = flag. Carry set = loaded,
;   flag and checksum right. No carry: A = TB_ERR_*.
;
; The same method as the ROM: a pulse is timed by counting samples of the EAR
; bit (B) until it changes; a bit is two pulses, a 1 if B ends above a
; threshold. What differs, and why:
; - the sample loop doesn't check SPACE (43 T-states per sample, the ROM's
;   59), so short pulses are timed finer; SPACE is checked while waiting for
;   the pilot;
; - no 1 s wait after the first edge, and only TB_PAIRS pilot pairs are
;   needed (the ROM: 256), so the modem's pilot can be ~0.05 s, not 2 s;
; - waiting for the pilot gives up after tb_limit edge tries (TB_ERR_NONE;
;   0 = 65536, about 3.5 minutes: the menu waits like the ROM, for a slow
;   fetch or a Wi-Fi join; the speed test sets TB_WAIT, about 4 s);
; - it always loads (no VERIFY).
; The OUTs to port 0xFE are the ROM's (border stripes, MIC bit 3 set): the EAR
; bit a 48K reads depends on them.

TB_DELAY	equ	0	; the edge routine's delay loop, 16 T each (ROM 0x16)
TB_PILOT_LO	equ	1	; B start for a pilot pair (ROM 0x9C)
TB_PILOT_MIN	equ	2	; the pair counts if B ends above this (ROM 0xC6)
TB_PAIRS	equ	3	; 256 - pilot pairs needed (ROM 0: 256 pairs)
TB_SYNC_LO	equ	4	; B start looking for the sync pulse (ROM 0xC9)
TB_SYNC_MAX	equ	5	; a sync pulse if B ends below this (ROM 0xD4)
TB_BIT_LO	equ	6	; B start for a bit (ROM 0xB0)
TB_BYTE_LO	equ	7	; B start for a byte's first bit: a byte's extra
				;   work, in samples, already counted (ROM 0xB2)
TB_BIT_THR	equ	8	; a 1 if B ends above this (ROM 0xCB)
TB_SIZE		equ	9

TB_ERR_DATA	equ	4	; a pulse too long or short, wrong flag or checksum
TB_ERR_BREAK	equ	2	; SPACE
TB_ERR_NONE	equ	5	; no pilot heard

; The parameters' values as assembled: the ROM's. The snapshot stub
; (zx/snap/stub.asm) has no room for turbo_setup: it does DEFINE TB_STUB and
; sets all the TB_V_* values itself (and keeps interrupts off).
	IFNDEF TB_STUB
TB_V_DELAY	equ	0x16
TB_V_PILOT_LO	equ	0x9C
TB_V_PILOT_MIN	equ	0xC6
TB_V_PAIRS	equ	0
TB_V_SYNC_LO	equ	0xC9
TB_V_SYNC_MAX	equ	0xD4
TB_V_BIT_LO	equ	0xB0
TB_V_BYTE_LO	equ	0xB2
TB_V_BIT_THR	equ	0xCB
TB_V_LIMIT	equ	0
	ENDIF

TB_WAIT		equ	1400	; edge tries while waiting for the pilot (~4 s)
TB_BORDCR	equ	23624	; system variable BORDCR: border colour * 8

	IFNDEF TB_STUB
turbo_setup:
	ld	a,(hl)
	ld	(tb_p_delay+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_pilot_lo+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_pilot_min+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_pairs+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_sync_lo+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_sync_max+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_bit_lo+1),a
	ld	(tb_p_bit_lo2+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_byte_lo+1),a
	inc	hl
	ld	a,(hl)
	ld	(tb_p_bit_thr+1),a
	ret
	ENDIF

turbo_load:
	scf				; as LD-BYTES: carry = LOAD, and Z clear
	inc	d			;   in F' until the flag byte is done
	ex	af,af'
	dec	d
	di
	ld	hl,tb_ret		; every exit goes through tb_ret
	push	hl
	ld	a,TB_ERR_NONE
	ld	(tb_err),a
	ld	hl,(tb_limit)
	ld	(tb_wait),hl
	ld	a,0x0F			; border white, MIC off
	out	(0xFE),a
	in	a,(0xFE)
	and	0x40			; C: the EAR level (bit 6), border red
	or	0x02
	ld	c,a
tb_start:					; wait for an edge, then the pilot
	ld	hl,(tb_wait)
	dec	hl
	ld	(tb_wait),hl
	ld	a,h
	or	l
	jr	z,tb_give_up
	ld	a,0x7F			; SPACE?
	in	a,(0xFE)
	rra
	jr	nc,tb_break
	ld	b,0
	call	tb_edge1
	jr	nc,tb_start
tb_p_pairs:
	ld	h,TB_V_PAIRS		; (TB_PAIRS)
tb_leader:
tb_p_pilot_lo:
	ld	b,TB_V_PILOT_LO		; (TB_PILOT_LO)
	call	tb_edge2
	jr	nc,tb_start
tb_p_pilot_min:
	ld	a,TB_V_PILOT_MIN	; (TB_PILOT_MIN)
	cp	b
	jr	nc,tb_start		; too short for a pilot pair
	inc	h
	jr	nz,tb_leader
tb_sync:
tb_p_sync_lo:
	ld	b,TB_V_SYNC_LO		; (TB_SYNC_LO)
	call	tb_edge1
	jr	nc,tb_start
tb_at_sync:
	ld	a,b
tb_p_sync_max:
	cp	TB_V_SYNC_MAX		; (TB_SYNC_MAX)
	jr	nc,tb_sync		; still the pilot
	ld	a,TB_ERR_DATA		; from here on, a failure is a data error
	ld	(tb_err),a
	call	tb_edge1		; the second sync pulse
	ret	nc
	ld	a,c			; stripes blue/yellow from here
	xor	0x03
	ld	c,a
	ld	h,0			; H: the checksum
tb_p_bit_lo:
	ld	b,TB_V_BIT_LO		; (TB_BIT_LO)
	jr	tb_marker
tb_loop:					; a byte is in L
	ex	af,af'
	jr	nz,tb_flag		; the first byte is the flag
	ld	(ix+0),l
	inc	ix
	jr	tb_dec
tb_flag:
	rl	c			; keep the carry (LOAD)
	xor	l			; A' was the flag wanted
	ret	nz			; wrong flag (carry clear)
	ld	a,c
	rra
	ld	c,a
	inc	de			; the flag isn't counted
tb_dec:
	dec	de
	ex	af,af'
tb_p_byte_lo:
	ld	b,TB_V_BYTE_LO		; (TB_BYTE_LO)
tb_marker:
	ld	l,1			; the 1 shifts out after 8 bits
tb_bits:
	call	tb_edge2
	ret	nc			; a pulse too long
tb_p_bit_thr:
	ld	a,TB_V_BIT_THR		; (TB_BIT_THR)
	cp	b
	rl	l
tb_p_bit_lo2:
	ld	b,TB_V_BIT_LO		; (TB_BIT_LO)
	jp	nc,tb_bits
	ld	a,h
	xor	l
	ld	h,a
	ld	a,d
	or	e
	jr	nz,tb_loop
	ld	a,h			; the checksum byte made H 0: carry set
	cp	1
	ret
tb_break:
	ld	a,TB_ERR_BREAK
	ld	(tb_err),a
	or	a
	ret
tb_give_up:
	or	a			; (tb_err is still TB_ERR_NONE)
	ret

; tb_ret: border back, interrupts on; no carry: A = the error.
tb_ret:
	push	af
	ld	a,(TB_BORDCR)
	and	0x38
	rrca
	rrca
	rrca
	out	(0xFE),a
	pop	af
	IFNDEF TB_STUB			; (the snapshot stub, zx/snap/stub.asm: the
	ei				;   ROM's interrupt would write into the
	ENDIF				;   game's system variables)
	ret	c
	ld	a,(tb_err)
	or	a			; (carry clear)
	ret

; tb_edge2 / tb_edge1: two edges / one edge. B counts samples up from its
; start; carry set = the edge came, C's level and the border flipped. No
; carry: B wrapped to 0 (no edge in time).
tb_edge2:
	call	tb_edge1
	ret	nc
tb_edge1:
tb_p_delay:
	ld	a,TB_V_DELAY		; (TB_DELAY)
.d:
	dec	a
	jr	nz,.d
	and	a
.s:
	inc	b			; 4
	ret	z			; 5
	in	a,(0xFE)		; 11 (A: any half-row; only bit 6 counts)
	xor	c			; 4
	and	0x40			; 7
	jr	z,.s			; 12 -> 43 T-states per sample
	ld	a,c
	cpl
	ld	c,a
	and	0x07
	or	0x08
	out	(0xFE),a
	scf
	ret

tb_err:		db	0
tb_limit:	dw	TB_V_LIMIT		; edge tries while waiting for a pilot
tb_wait:	dw	0
