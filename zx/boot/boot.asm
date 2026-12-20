; boot.asm - the fast start (M9c): a BASIC loader that brings its own turbo
; loader and loads the ZX MODEM menu at four times the ROM's speed.
;
; Build (after the menu, which writes zxmenu.bin):
;   sjasmplus --inc=zx/lib zx/boot/boot.asm -> zxboot.tap
;
; PLAY plays zxboot.tap at ROM speed (LOAD "" loads it; it starts at line 20),
; then the menu's code as one fast block: flag 0xFF, the modem's fast reply
; timing (docs/link-protocol.md 2.1). The program:
;
;   10 REM <the stub>
;   20 CLEAR 32767: RANDOMIZE USR (PEEK 23635+256*PEEK 23636+5)
;
; PEEK 23635/23636 is PROG, where the program starts (23755 on a bare 48K,
; elsewhere with an Interface 1), so USR calls the first byte after line
; 10's REM wherever it is. Line 10 is never run, so its bytes don't matter
; to BASIC. USR hands the address over in BC; the stub copies the rest of
; itself to BODY_AT (fixed, uncontended, free at boot) and runs it there,
; because the turbo loader patches its own code at fixed addresses.
;
; The body loads the menu to 0x8000 and jumps to it, as RANDOMIZE USR 32768
; would (the menu's RET still goes back to BASIC). If the block doesn't load
; it says "Press PLAY again" and waits for it again; SPACE: back to BASIC.
; The old two-part tape (zxmenu.tap, all at ROM speed) stays: PLAY held 2-5 s.

	DEVICE ZXSPECTRUM48

BODY_AT		equ	0xF000		; above RAMTOP, below the UDGs
MENU_AT		equ	0x8000
FAST_MARK	equ	23728		; unused system variable (48K): the menu
FAST_MAGIC	equ	0xF5		;   came from the fast start (as sdk/zxsys.inc)

T_REM		equ	0xEA
T_CLEAR		equ	0xFD
T_RANDOMIZE	equ	0xF9
T_USR		equ	0xC0
T_PEEK		equ	0xBE

ROM_CHAN_OPEN	equ	0x1601

; The menu's length: its code is included here only to be measured (not
; saved; the modem sends zxmenu.bin itself).
	org	MENU_AT
menu_bin:
	incbin	"zxmenu.bin"
MENU_LEN	equ	$ - menu_bin

; A number in a BASIC line: its digits, then 0x0E and the hidden 5-byte
; integer form.
	MACRO	NUM digits, value
	db	digits, 0x0E, 0, 0
	dw	value
	db	0
	ENDM

	org	0xC000
basic:
	db	0,10				; 10 REM <stub>
	dw	l10_end - l10
l10:
	db	T_REM
stub:						; BC = stub (from USR)
	ld	h,b
	ld	l,c
	ld	de,body - stub
	add	hl,de
	ld	de,BODY_AT
	ld	bc,BODY_LEN
	ldir
	jp	BODY_AT
body:
	DISP	BODY_AT
boot_main:
	ld	hl,boot_params
	call	turbo_setup
	ld	hl,0				; wait for the pilot as long as
	ld	(tb_limit),hl			;   it takes (~3.5 min a try)
.again:
	ld	ix,MENU_AT
	ld	de,MENU_LEN
	ld	a,0xFF
	call	turbo_load
	jr	nc,.failed
	ld	a,FAST_MAGIC			; loaded: the menu may ask for fast
	ld	(FAST_MARK),a			;   replies from its first request
	jp	MENU_AT				; start the menu
.failed:
	cp	TB_ERR_BREAK
	ret	z				; SPACE: back to BASIC
	ld	a,2				; "Press PLAY again" (upper screen)
	call	ROM_CHAN_OPEN
	ld	hl,s_again
.print:
	ld	a,(hl)
	or	a
	jr	z,.again
	rst	0x10
	inc	hl
	jr	.print

; The loader's parameters for the modem's fast timing (zx/lib/net.asm
; link_fast_params; host/turbo/turbotest --speeds 4).
boot_params:
	db	0x01,0xDE,0xEB,0xE0,0xEC,0xF2,0xDE,0xE1,0xE8
s_again:
	db	13,"Press PLAY again",0

	include	"turbo.asm"
	ENT
BODY_LEN	equ	$ - body
	db	0x0D
l10_end:
	db	0,20				; 20 CLEAR 32767: RANDOMIZE USR (...)
	dw	l20_end - l20
l20:
	db	T_CLEAR
	NUM	"32767", 32767
	db	':',T_RANDOMIZE,T_USR,'(',T_PEEK
	NUM	"23635", 23635
	db	'+'
	NUM	"256", 256
	db	'*',T_PEEK
	NUM	"23636", 23636
	db	'+'
	NUM	"5", 5
	db	')',0x0D
l20_end:
basic_end:

	ASSERT	BODY_AT + BODY_LEN <= 0xFF58	; below the UDGs

	EMPTYTAP "zxboot.tap"
	SAVETAP  "zxboot.tap", BASIC, "ZX MODEM", basic, basic_end - basic, 20
