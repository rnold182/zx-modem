; zxdb.asm - app 3: the ZXDB Loader.
;
; Build: sjasmplus --inc=sdk apps/zxdb/zxdb.asm -> zxdb.bin
; A ZX MODEM app (docs/app-api.md), loaded at APP_ADDR by the menu.
;
; Step Z1 (this version): load a tape from an address. Type the address of
; a .tap or .tzx (or a .zip holding one); a path starting with / is on
; spectrumcomputing.co.uk, where ZXDB's files are. The modem's tape service
; (0x05, docs/link-protocol.md) fetches and checks it, and the app shows its
; name, kind and playing time. ENTER loads it: the app asks the modem to
; play it and starts the ROM's LOAD "" itself (start_load), so the game
; loads exactly as from a real tape. Search and results come in Z2/Z3.

	DEVICE ZXSPECTRUM48

	include	"zxsys.inc"
	include	"ui.inc"
	include	"zxmodem_api.inc"

SVC_TAPE	equ	0x05
RESP_ERROR	equ	1
RESP_TAPE	equ	8
REPLY		equ	APP_SPARE	; replies land here
REPLY_SIZE	equ	512
URL_MAX		equ	63		; what edit_line takes

; ROM and system variables for start_load
ERR_NR		equ	23610
TV_FLAG		equ	23612
NEWPPC		equ	23618
NSPPC		equ	23620
PPC		equ	23621
VARS		equ	23627
PROG		equ	23635
DATADD		equ	23639
ERR_SP		equ	23613
E_LINE		equ	23641
WORKSP		equ	23649
STKBOT		equ	23651
STKEND		equ	23653
FLAGX		equ	23665
DF_SZ		equ	23659
RAMTOP		equ	23730
RAMTOP_TOP	equ	0xFF57		; a 48K's RAMTOP after power-on
ROM_MAIN_4	equ	0x1303
ROM_SET_MIN	equ	0x16B0
ROM_LDIR_RET	equ	0x33C3		; LDIR, RET (in the calculator's code)
PRBUFF		equ	0x5B00		; the printer buffer: free, 256 bytes
CLEAR_TO	equ	0xFEFF		; the machine stack is above
ROM_CHAN_OPEN	equ	0x1601
ROM_LINE_SCAN	equ	0x12B4		; MAIN-2, just after the editor returns
T_LOAD		equ	0xEF

ROW_FIELD	equ	5
ROW_INFO	equ	9

	org	APP_ADDR

zxdb:
	ld	a,A_BODY
	call	scr_cls
	ld	hl,s_title
	call	draw_title
	ld	bc,2*256+0
	ld	a,A_BODY
	ld	hl,s_ask
	call	text_at
	ld	bc,3*256+0
	ld	a,A_HINT
	ld	hl,s_ask2
	call	text_at
.ask:
	ld	b,22
	ld	a,A_HINT
	call	scr_clear_row
	ld	hl,s_keys_edit
	call	scr_print
	ld	hl,field
	ld	b,URL_MAX
	ld	c,0
	ld	d,ROW_FIELD
	call	edit_line
	ret	nc			; CAPS+1: back to the menu
	ld	a,(field)
	or	a
	jr	z,.ask
	call	clear_info
	call	load_tape		; carry: a tape is ready
	jr	nc,.ask
	ld	b,22
	ld	a,A_HINT
	call	scr_clear_row
	ld	hl,s_keys_load
	call	scr_print
.key:
	call	wait_key
	cp	K_ENTER
	jr	z,play
	cp	K_EDIT
	jr	z,.ask
	jr	.key

; Ask the modem to play the tape (no reply: the tape follows in ~1 s), then
; LOAD "" as if typed.
play:
	ld	hl,req_play
	ld	bc,2
	call	link_request
	; fall through

; start_load: leave everything and run LOAD "" through the ROM's own main
; loop, on a machine set up as after power-on. RAMTOP goes back to the top
; (the fast start's CLEAR 32767 put it below the menu; some loaders load
; over a low stack), with the machine stack under it as CLEAR builds it:
; the GO SUB end marker, then the address errors return to (MAIN-4), which
; ERR_SP points at, as the main loop has it. The edit line becomes LOAD ""
; and the ROM goes on as if ENTER had been pressed on it: it checks the
; line (LINE-SCAN) and runs it. Nothing of the menu or the app is needed
; after this, so the game may load over them.
start_load:
	di
	ld	iy,0x5C3A
	ld	hl,RAMTOP_TOP
	ld	(RAMTOP),hl
	ld	(hl),0x3E		; the GO SUB stack's end marker
	dec	hl
	ld	sp,hl
	ld	hl,ROM_MAIN_4		; where errors go
	push	hl
	ld	(ERR_SP),sp
	ld	hl,(PROG)		; no program, no variables, as after NEW
	ld	(VARS),hl		;   (the fast start's BASIC is still there;
	ld	(hl),0x80		;   protected loaders count on the
	inc	hl			;   addresses a fresh 48K has)
	ld	(E_LINE),hl
	ld	hl,0
	ld	(NEWPPC),hl
	ld	(PPC),hl
	ld	hl,(PROG)		; DATA starts before the program, as NEW
	dec	hl			;   leaves it
	ld	(DATADD),hl
	xor	a
	ld	(NSPPC),a
	ld	(TV_FLAG),a
	ld	(FLAGS2),a
	call	ROM_SET_MIN		; empty edit line and work space
	ld	hl,(E_LINE)
	ld	(hl),T_LOAD		; LOAD "" ENTER
	inc	hl
	ld	(hl),'"'
	inc	hl
	ld	(hl),'"'
	inc	hl
	ld	(hl),0x0D
	inc	hl
	ld	(hl),0x80		; end marker
	inc	hl
	ld	(WORKSP),hl
	ld	(STKBOT),hl
	ld	(STKEND),hl
	xor	a
	ld	(FLAGX),a		; not INPUT mode
	ld	a,2
	ld	(DF_SZ),a
	ld	a,0xFF
	ld	(ERR_NR),a		; no error
	ld	a,0x38			; the ROM's colours: black on white,
	ld	(23693),a		;   ATTR_P
	ld	(23624),a		;   BORDCR (white border)
	ld	a,7
	out	(0xFE),a
	ld	hl,finish		; the rest runs in the printer buffer:
	ld	de,PRBUFF		;   it clears the memory the app is in
	ld	bc,FINISH_LEN
	ldir
	jp	PRBUFF

; finish (copied to the printer buffer): free memory to zeros, as after
; power-on (the ROM's RAM test leaves it so, and some loaders count on it:
; Double Dare jumps to 0x8000 to slide through zeros into its code), from
; the end of the work space up to just under the machine stack. Then the
; screen, channel K, and on into the ROM.
finish:
	DISP	PRBUFF
	ld	de,(STKEND)
	ld	hl,CLEAR_TO
	or	a
	sbc	hl,de			; bytes after the first
	ld	b,h
	ld	c,l
	ld	h,d
	ld	l,e
	ld	(hl),0
	inc	de
	ldir
	call	ROM_CLS
	xor	a
	call	ROM_CHAN_OPEN		; channel K, as the main loop has it
	; and the printer buffer to zeros too, this routine with it: the ROM's
	; own LDIR, RET (in every 48K ROM) does it and returns into the ROM
	ld	hl,ROM_LINE_SCAN
	push	hl
	ld	hl,PRBUFF
	ld	de,PRBUFF+1
	ld	bc,255
	ld	(hl),0
	ei
	jp	ROM_LDIR_RET
	ENT
FINISH_LEN	equ	$ - finish
	ASSERT	FINISH_LEN <= 256

; load_tape: send L with the address in field, show the reply. Carry = a
; tape is ready.
load_tape:
	ld	bc,ROW_INFO*256+0
	ld	a,A_MSG
	ld	hl,s_fetching
	call	text_at
	; the request: 0x05 'L' url 0
	ld	de,req_url
	ld	a,(field)
	cp	'/'			; a path: on spectrumcomputing.co.uk
	jr	nz,.copy
	ld	hl,s_host
	call	copy_str
.copy:
	ld	hl,field
	call	copy_str
	xor	a
	ld	(de),a
	inc	de
	ld	hl,req
	ex	de,hl
	or	a
	sbc	hl,de			; length
	ld	b,h
	ld	c,l
	ex	de,hl
	call	link_request
	ld	ix,REPLY
	ld	de,REPLY_SIZE
	call	link_receive
	push	af
	push	bc
	call	clear_info
	pop	bc
	pop	af
	jr	nc,.link_error
	cp	RESP_TAPE
	jr	z,.tape
	; an error: [code] text
	ld	hl,REPLY+1
	dec	bc
	call	show_error
	or	a
	ret
.link_error:
	ld	hl,s_link_err
	ld	bc,ROW_INFO*256+0
	ld	a,A_ERR
	call	text_at
	or	a
	ret
.tape:					; [format][blocks:2][seconds:2][stops] name
	ld	(name_end),bc
	ld	bc,ROW_INFO*256+0
	call	scr_at
	ld	a,A_TITLE
	ld	(scr_attr),a
	ld	hl,REPLY+6
	ld	bc,(name_end)
	ld	a,c
	sub	6
	ld	b,a
	jr	z,.no_name
.name:
	ld	a,(hl)
	call	scr_putc
	inc	hl
	djnz	.name
.no_name:
	ld	bc,(ROW_INFO+1)*256+0
	call	scr_at
	ld	a,A_BODY
	ld	(scr_attr),a
	ld	hl,s_tap
	ld	a,(REPLY)
	cp	2
	jr	nz,.kind
	ld	hl,s_tzx
.kind:
	call	scr_print
	ld	hl,(REPLY+1)		; blocks
	call	print_num
	ld	hl,s_blocks
	call	scr_print
	ld	hl,(REPLY+3)		; seconds -> m:ss
	ld	de,60
	call	divide			; HL = minutes, A = seconds
	push	af
	call	print_num
	ld	a,':'
	call	scr_putc
	pop	af
	call	scr_dec2
	ld	a,(REPLY+5)		; stops: a multi-load game
	or	a
	jr	z,.ready
	ld	bc,(ROW_INFO+3)*256+0
	ld	a,A_MSG
	ld	hl,s_stops
	call	text_at
	ld	bc,(ROW_INFO+4)*256+0
	ld	a,A_MSG
	ld	hl,s_stops2
	call	text_at
.ready:
	scf
	ret

; show_error: HL = text, BC = its length (up to 64 shown), on ROW_INFO.
show_error:
	push	bc
	ld	bc,ROW_INFO*256+0
	call	scr_at
	ld	a,A_ERR
	ld	(scr_attr),a
	pop	bc
	ld	a,b
	or	a
	jr	nz,.cut
	ld	a,c
	cp	65
	jr	c,.len
.cut:
	ld	a,64
.len:
	or	a
	ret	z
	ld	b,a
.char:
	ld	a,(hl)
	call	putc_wrap
	inc	hl
	djnz	.char
	ret

clear_info:
	ld	b,ROW_INFO
.row:
	push	bc
	ld	a,A_BODY
	call	scr_clear_row
	pop	bc
	inc	b
	ld	a,b
	cp	ROW_INFO+6
	jr	c,.row
	ret

; copy_str: HL 0-terminated -> DE (without the 0); DE ends after it.
copy_str:
	ld	a,(hl)
	or	a
	ret	z
	ld	(de),a
	inc	hl
	inc	de
	jr	copy_str

; divide: HL / DE -> HL quotient, A remainder (DE < 256).
divide:
	ld	bc,0
.loop:
	or	a
	sbc	hl,de
	jr	c,.done
	inc	bc
	jr	.loop
.done:
	add	hl,de
	ld	a,l
	ld	h,b
	ld	l,c
	ret

; print_num: HL 0-65535, no leading zeros.
print_num:
	ld	e,0			; digits printed so far
	ld	bc,-10000
	call	.digit
	ld	bc,-1000
	call	.digit
	ld	bc,-100
	call	.digit
	ld	bc,-10
	call	.digit
	ld	a,l
	add	a,'0'
	jp	scr_putc
.digit:
	ld	a,'0'-1
.sub:
	inc	a
	add	hl,bc
	jr	c,.sub
	sbc	hl,bc
	cp	'0'
	jr	nz,.print
	inc	e
	dec	e
	ret	z			; a leading zero
.print:
	inc	e
	jp	scr_putc

s_title:	db	"ZXDB Loader",0
s_ask:		db	"Address of a .tap, .tzx or .zip:",0
s_ask2:		db	"(/path: on spectrumcomputing)",0
s_keys_edit:	db	"ENTER fetch  CAPS+1 back",0
s_keys_load:	db	"ENTER load  CAPS+1 other",0
s_fetching:	db	"Fetching...",0
s_link_err:	db	"No reply from the modem",0
s_tap:		db	"TAP, ",0
s_tzx:		db	"TZX, ",0
s_blocks:	db	" blocks, ",0
s_stops:	db	"Multi-load: at each stop, press",0
s_stops2:	db	"PLAY on the modem to go on.",0
s_host:		db	"https://spectrumcomputing.co.uk",0

req_play:	db	SVC_TAPE,'P'
req:		db	SVC_TAPE,'L'
req_url:	ds	32+URL_MAX+1
field:		ds	URL_MAX+1
name_end:	dw	0

	SAVEBIN	"zxdb.bin", APP_ADDR, $ - APP_ADDR
