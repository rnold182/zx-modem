; linktest.asm - app 4: the link speed test (M9a).
;
; Build: sjasmplus --inc=sdk --inc=zx/lib apps/linktest/linktest.asm -> linktest.bin
; A ZX MODEM app (docs/app-api.md), loaded at APP_ADDR by the menu.
;
; How fast can the modem send to this Spectrum? Round after round, for each
; speed in speeds.inc (made by host/turbo/turbotest), it asks the modem for a
; 1 KB test block with that speed's pulse lengths (system T), loads it with
; zx/lib/turbo.asm set up for that speed, and checks every byte against the
; test pattern. Each row counts the blocks that arrived right (OK) and wrong
; (BAD), and says how the last one went. SPACE stops.
;
; The loader is included here for the test; M9b moves it into the menu.

	DEVICE ZXSPECTRUM48

	include	"zxsys.inc"
	include	"ui.inc"
	include	"zxmodem_api.inc"

TEST_LEN	equ	1024
BUF		equ	APP_SPARE	; the block lands here
REC_SIZE	equ	27		; name 4, bit/s 2, pulses 12, loader 9
REC_BPS		equ	4
REC_PULSES	equ	6
REC_PARAMS	equ	18
ROW0		equ	4		; the first speed's row
COL_BPS		equ	6
COL_OK		equ	13
COL_BAD		equ	19
COL_LAST	equ	26

	org	APP_ADDR

link_test:
	ld	hl,counts		; counts to 0
	ld	de,counts+1
	ld	bc,SPEEDS_N*6-1		; (and lasts)
	ld	(hl),0
	ldir
	xor	a
	ld	(round),a
	call	frame
.round:
	ld	hl,round
	inc	(hl)
	ld	bc,21*256+1		; "Round n"
	ld	a,A_MSG
	ld	hl,s_round
	call	text_at
	ld	a,(round)
	call	scr_dec
	xor	a
	ld	(spd),a
.speed:
	call	one_test		; carry clear: SPACE
	jr	nc,.stop
	ld	hl,spd
	inc	(hl)
	ld	a,(hl)
	cp	SPEEDS_N
	jr	c,.speed
	jr	.round
.stop:
	ld	bc,21*256+1
	ld	a,A_MSG
	ld	hl,s_stopped
	call	text_at
	call	wait_key
	ret				; back to the menu

; one_test: the test at speed spd. Carry clear = SPACE was pressed.
one_test:
	call	rec_ptr			; IX = the speed's record
	ld	a,A_SEL			; its row highlighted meanwhile
	call	draw_row
	; the request: 0x00 'T' pulses(12) length(2) seed(1)
	push	ix
	pop	hl
	ld	de,REC_PULSES
	add	hl,de
	ld	de,req_pulses
	ld	bc,12
	ldir
	ld	a,(round)		; a different pattern every time (never 0)
	ld	b,a
	ld	a,(spd)
	add	a,a
	add	a,a
	add	a,a
	add	a,b
	or	1
	ld	(req_seed),a
	ld	(seed),a
	ld	hl,req
	ld	bc,REQ_LEN
	call	link_request		; (SPACE here: turbo_load sees it too)
	call	rec_ptr
	push	ix
	pop	hl
	ld	de,REC_PARAMS
	add	hl,de
	call	turbo_setup
	ld	hl,TB_WAIT		; give up after ~4 s
	ld	(tb_limit),hl
	ld	ix,BUF
	ld	de,TEST_LEN
	ld	a,0x91
	call	turbo_load
	jr	c,.loaded
	cp	TB_ERR_BREAK
	jr	z,.space
	ld	hl,s_bad		; a tape error
	cp	TB_ERR_NONE
	jr	nz,.bad
	ld	hl,s_none		; nothing heard
	jr	.bad
.loaded:
	call	check
	ld	hl,s_diff		; the checksum was right, the bytes not
	jr	nz,.bad
	ld	hl,s_ok
	call	set_last
	call	count_ptr		; OK + 1
	jr	.counted
.bad:
	call	set_last
	call	count_ptr
	inc	hl			; BAD + 1
	inc	hl
.counted:
	inc	(hl)
	jr	nz,.shown
	inc	hl
	inc	(hl)
.shown:
	call	rec_ptr
	ld	a,A_BODY
	call	draw_row
	scf
	ret
.space:
	call	rec_ptr
	ld	a,A_BODY
	call	draw_row
	or	a
	ret

; check: Z = BUF holds the test pattern for seed (as the modem makes it:
; 16 x 0x00, 16 x 0xFF, 16 x 0x55, then an 8-bit LFSR from seed).
check:
	ld	hl,BUF
	xor	a
	call	.same16
	ret	nz
	ld	a,0xFF
	call	.same16
	ret	nz
	ld	a,0x55
	call	.same16
	ret	nz
	ld	bc,TEST_LEN-48
	ld	a,(seed)
	ld	e,a
.lfsr:
	ld	a,e
	srl	a
	jr	nc,.n
	xor	0xB8
.n:
	ld	e,a
	cp	(hl)
	ret	nz
	inc	hl
	dec	bc
	ld	a,b
	or	c
	jr	nz,.lfsr
	ret				; (Z)
.same16:
	ld	b,16
.s:
	cp	(hl)
	ret	nz
	inc	hl
	djnz	.s
	ret

; set_last: speed spd's last result is the text at HL.
set_last:
	push	hl			; (last_ptr uses DE)
	call	last_ptr
	pop	de
	ld	(hl),e
	inc	hl
	ld	(hl),d
	ret

; last_ptr: HL = the address of speed spd's last result (a text, or 0).
last_ptr:
	ld	a,(spd)
	add	a,a
	ld	e,a
	ld	d,0
	ld	hl,lasts
	add	hl,de
	ret

; rec_ptr: IX = the record of speed spd.
rec_ptr:
	ld	a,(spd)
	ld	ix,speeds
	ld	de,REC_SIZE
	or	a
	ret	z
	ld	b,a
.l:
	add	ix,de
	djnz	.l
	ret

; count_ptr: HL = speed spd's OK count (its BAD count follows).
count_ptr:
	ld	a,(spd)
	add	a,a
	add	a,a
	ld	e,a
	ld	d,0
	ld	hl,counts
	add	hl,de
	ret

; draw_row: speed spd's row in attribute A: name, bit/s, OK, BAD, last.
draw_row:
	ld	(row_attr),a
	ld	a,(spd)
	add	a,ROW0
	ld	b,a
	ld	a,(row_attr)
	call	scr_clear_row
	ld	a,(row_attr)
	ld	(scr_attr),a
	ld	a,(spd)			; the name: "4.5x"
	add	a,ROW0
	ld	b,a
	ld	c,1
	call	scr_at
	push	ix
	pop	hl
	ld	b,4
.name:
	ld	a,(hl)
	cp	' '
	jr	z,.x
	call	scr_putc
	inc	hl
	djnz	.name
.x:
	ld	a,'x'
	call	scr_putc
	ld	l,(ix+REC_BPS)
	ld	h,(ix+REC_BPS+1)
	ld	c,COL_BPS
	call	num_at
	call	count_ptr
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	inc	hl
	push	hl
	ex	de,hl
	ld	c,COL_OK
	call	num_at
	pop	hl
	ld	e,(hl)
	inc	hl
	ld	d,(hl)
	ex	de,hl
	ld	c,COL_BAD
	call	num_at
	ld	a,(spd)
	add	a,ROW0
	ld	b,a
	ld	c,COL_LAST
	call	scr_at
	call	last_ptr
	ld	a,(hl)
	inc	hl
	ld	h,(hl)
	ld	l,a
	or	h
	ret	z			; not tested yet
	jp	scr_print

; num_at: HL as a number, right-aligned in 5 cells ending before column C+5,
; on the row of spd.
num_at:
	push	hl
	ld	a,(spd)
	add	a,ROW0
	ld	b,a
	call	scr_at
	pop	hl
	ld	de,numbuf+5
	ld	b,5
.d:
	push	bc
	call	div10			; HL = HL / 10, A = remainder
	pop	bc
	add	a,'0'
	dec	de
	ld	(de),a
	ld	a,h
	or	l
	jr	z,.pad
	djnz	.d
	jr	.out
.pad:
	dec	b
	jr	z,.out
.p:
	dec	de
	ld	a,' '
	ld	(de),a
	djnz	.p
.out:
	ld	hl,numbuf
	jp	scr_print

; div10: HL = HL / 10, A = HL mod 10.
div10:
	ld	b,16
	xor	a
.l:
	add	hl,hl
	rla
	cp	10
	jr	c,.n
	sub	10
	inc	l
.n:
	djnz	.l
	ret

; frame: title, the table's head and rows, the hint.
frame:
	ld	a,A_BODY
	call	scr_cls
	ld	hl,s_title
	call	draw_title
	ld	bc,2*256+1
	ld	a,A_HINT
	ld	hl,s_head
	call	text_at
	ld	bc,18*256+1
	ld	a,A_HINT
	ld	hl,s_help1
	call	text_at
	ld	bc,19*256+1
	ld	a,A_HINT
	ld	hl,s_help2
	call	text_at
	ld	bc,23*256+1
	ld	a,A_HINT
	ld	hl,s_keys
	call	text_at
	xor	a
	ld	(spd),a
.rows:
	call	rec_ptr
	ld	a,A_BODY
	call	draw_row
	ld	hl,spd
	inc	(hl)
	ld	a,(hl)
	cp	SPEEDS_N
	jr	c,.rows
	ret

	include	"turbo.asm"

; ---- Data ----------------------------------------------------------------------

req:		db	0x00,'T'
req_pulses:	ds	12
		dw	TEST_LEN
req_seed:	db	1
REQ_LEN		equ	$-req

s_title:	db	"LINK SPEED TEST",0
s_head:		db	"Speed bit/s    OK   BAD  Last",0
s_help1:	db	"1 KB blocks from the modem at",0
s_help2:	db	"each speed; 1x is ROM speed.",0
s_keys:		db	"SPACE stop",0
s_round:	db	"Round ",0
s_stopped:	db	"Stopped. Any key: menu  ",0
s_ok:		db	"ok",0
s_bad:		db	"BAD",0
s_none:		db	"none",0
s_diff:		db	"diff",0

speeds:
	include	"speeds.inc"
SPEEDS_N	equ	($-speeds)/REC_SIZE

round:		db	0
spd:		db	0
seed:		db	1
row_attr:	db	0
numbuf:		ds	5
		db	0
counts:		ds	SPEEDS_N*4	; per speed: OK, BAD (16-bit)
lasts:		ds	SPEEDS_N*2	; per speed: its last result's text

	SAVEBIN	"linktest.bin",APP_ADDR,$-APP_ADDR
