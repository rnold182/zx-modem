; harness.asm - zx/lib/turbo.asm on its own, for host/turbo/turbotest (an
; emulated Z80 feeds it a pulse stream on the EAR bit).
;
; The host fills h_params, h_len and h_flag, starts at h_main and stops at
; h_done; the block is loaded to 0xC000.

	DEVICE ZXSPECTRUM48

	org	0x8000
h_main:
	ld	hl,h_params
	call	turbo_setup
	ld	hl,TB_WAIT
	ld	(tb_limit),hl
	ld	ix,0xC000
	ld	de,(h_len)
	ld	a,(h_flag)
	call	turbo_load
	ld	(h_result),a
	ld	a,0
	rla				; the carry
	ld	(h_carry),a
h_done:
	jr	h_done

h_params:	ds	TB_SIZE
h_len:		dw	0
h_flag:		db	0x91
h_result:	db	0
h_carry:	db	0

	include	"turbo.asm"

	SAVEBIN	"turbo_harness.bin",0x8000,$-0x8000
