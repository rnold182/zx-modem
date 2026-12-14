; zxdb.asm - app 3: the ZXDB Loader.
;
; Build: sjasmplus --inc=sdk apps/zxdb/zxdb.asm -> zxdb.bin
; A ZX MODEM app (docs/app-api.md), loaded at APP_ADDR by the menu.
;
; Search ZXDB, the Spectrum software database, pick a title and one of its
; tape files, and load it. The modem's zxdb service (0x06) turns ZXDB's JSON
; into short records: a page of ten results (S), one title and its tape
; files (E). Its tape service (0x05) fetches the file, unzips and checks it
; (L) and plays it (P), while the app starts the ROM's LOAD "" itself
; (start_load), so the game loads exactly as from a real tape. A title whose
; rights holders refused distribution is listed but has no files to load.
; Typing an address instead of a search (/path on spectrumcomputing.co.uk,
; or http...) loads that tape directly.
;
; Snapshots (.z80, .sna, 48K only; Z5): the modem reads one into a RAM image
; and plans where a loader stub can run (components/snap). ENTER asks for
; the stub (S), moves it there with a jumper in the printer buffer and runs
; it: the stub asks for the memory itself (M), loads it at four times the
; ROM's speed and starts the game (zx/snap/stub.asm).
;
; Memory: the reply of each request lands in RX; a results page is copied
; to LIST (the menu's spare area) and a title to ENTRY, so going back from
; the details to the list, or from a tape to the details, needs no request.

	DEVICE ZXSPECTRUM48

	include	"zxsys.inc"
	include	"ui.inc"
	include	"zxmodem_api.inc"

SVC_TAPE	equ	0x05
SVC_ZXDB	equ	0x06
RESP_ERROR	equ	1
RESP_TAPE	equ	8
RESP_ZXDB_LIST	equ	9
RESP_ZXDB_ENTRY	equ	10
RESP_SNAP	equ	11
FMT_SNAP	equ	3		; the L reply's format: a snapshot
URL_MAX		equ	63		; what edit_line takes
PATH_MAX	equ	160		; a ZXDB file path
FILES_MAX	equ	12		; files in a title, at most

LIST		equ	APP_SPARE	; a results page: [total:2][page][count] records
LIST_SIZE	equ	1024		;   (at most ~800 bytes)
RX_SIZE		equ	3072		; a title with 12 files: at most ~2.9 KB
ENTRY_SIZE	equ	RX_SIZE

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
ROW_HINT	equ	22
ROW_LIST	equ	2		; results: two rows each, rows 2-21
ROW_FILES	equ	8		; details: one row per file, rows 8-19
ROW_COMMENT	equ	20		;   the chosen file's comment (or name)
COL_SIZE	equ	27		;   its size in KB

	org	APP_ADDR

; ---- The search screen -------------------------------------------------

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
	ld	a,ROW_INFO
	ld	(err_row),a
.ask:
	ld	hl,s_keys_edit
	call	hint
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
	call	is_address
	jr	nc,.search
	ld	hl,field		; an address: the tape at once
	call	load_tape
	jr	nc,.ask
	call	offer_tape		; (ENTER doesn't come back)
	call	clear_info
	jr	.ask
.search:
	ld	bc,ROW_INFO*256+0
	ld	a,A_MSG
	ld	hl,s_searching
	call	text_at
	xor	a
	call	fetch_page
	jr	nc,.ask			; (the error is on ROW_INFO)
	call	clear_info
	ld	a,(LIST+3)
	or	a
	jr	nz,.list
	ld	bc,ROW_INFO*256+0
	ld	a,A_MSG
	ld	hl,s_nomatch
	call	text_at
	jr	.ask
.list:
	call	list_screen
	jp	zxdb

; is_address: carry if field is a tape's address (/path or http...), not a
; search.
is_address:
	ld	hl,field
	ld	a,(hl)
	cp	'/'
	scf
	ret	z
	ld	de,s_http
.cmp:
	ld	a,(de)
	or	a
	scf
	ret	z			; all of "http" matched
	ld	a,(hl)
	or	0x20
	ex	de,hl
	cp	(hl)
	ex	de,hl
	jr	nz,.no
	inc	hl
	inc	de
	jr	.cmp
.no:
	or	a
	ret

; fetch_page: search for field, page A. Carry: the page is in LIST.
; Otherwise the error is shown at err_row and LIST is as it was.
fetch_page:
	ld	hl,req
	ld	(hl),SVC_ZXDB
	inc	hl
	ld	(hl),'S'
	inc	hl
	ld	(hl),a
	inc	hl
	ex	de,hl
	ld	hl,field
	call	copy_str
	xor	a
	ld	(de),a
	inc	de
	call	req_len
	ld	hl,req
	ld	e,RESP_ZXDB_LIST
	call	ask
	ret	nc
	ld	a,b			; 4 to LIST_SIZE-1 bytes
	cp	high LIST_SIZE
	jr	nc,bad_reply
	or	c
	jr	z,bad_reply
	ld	hl,RX
	ld	de,LIST
	ldir
	scf
	ret

bad_reply:
	ld	hl,s_bad
	call	strlen
	ld	b,0
	ld	c,a
	call	show_error
	or	a
	ret

; ---- The results ---------------------------------------------------------

; list_screen: the page in LIST; 6/7 choose, ENTER opens, N/M turn the page.
; Returns on CAPS+1.
list_screen:
	xor	a
	ld	(sel),a
.draw:
	call	draw_list
.key:
	call	wait_key
	cp	K_EDIT
	ret	z
	cp	K_DOWN
	jr	z,.down
	cp	'6'
	jr	z,.down
	cp	K_UP
	jr	z,.up
	cp	'7'
	jr	z,.up
	cp	K_ENTER
	jr	z,.open
	or	0x20
	cp	'n'
	jr	z,.next
	cp	'm'
	jr	z,.prev
	jr	.key
.down:
	ld	a,(sel)
	inc	a
	ld	hl,LIST+3
	cp	(hl)
	jr	nc,.key
	call	move_sel
	jr	.key
.up:
	ld	a,(sel)
	or	a
	jr	z,.key
	dec	a
	call	move_sel
	jr	.key
.next:					; if there are results after this page
	ld	a,(LIST+2)
	inc	a
	jr	z,.key
	ld	(new_page),a
	call	page_first		; HL = its first result's index
	ex	de,hl
	ld	hl,(LIST)
	or	a
	sbc	hl,de
	jr	c,.key
	jr	z,.key
	ld	a,(new_page)
	jr	.page
.prev:
	ld	a,(LIST+2)
	or	a
	jr	z,.key
	dec	a
.page:
	push	af
	ld	hl,s_searching
	call	hint_msg
	ld	a,ROW_HINT
	ld	(err_row),a
	pop	af
	call	fetch_page
	jr	nc,.err
	xor	a
	ld	(sel),a
	jr	.draw
.open:
	ld	a,(LIST+3)
	or	a
	jp	z,.key
	ld	a,(sel)
	call	rec_at			; its id: the first 3 bytes
	ld	de,req+2
	ld	bc,3
	ldir
	ld	hl,SVC_ZXDB+'E'*256
	ld	(req),hl
	ld	hl,s_opening
	call	hint_msg
	ld	a,ROW_HINT
	ld	(err_row),a
	ld	hl,req
	ld	bc,5
	ld	e,RESP_ZXDB_ENTRY
	call	ask
	jr	nc,.err
	ld	a,b
	or	c
	jr	z,.bad
	ld	hl,RX			; (link_receive kept it to RX_SIZE)
	ld	de,ENTRY
	ldir
	call	details_screen
	jp	.draw
.bad:
	call	bad_reply
.err:
	call	wait_key		; the error stays until a key
	jp	.draw

; move_sel: the selection to result A.
move_sel:
	push	af
	ld	a,(sel)
	ld	c,0
	call	draw_entry
	pop	af
	ld	(sel),a
	ld	c,1
	jp	draw_entry

; page_first: HL = new_page * 10.
page_first:
	ld	a,(new_page)
	jr	times10

; page_base: HL = the index of LIST's first result (its page * 10).
page_base:
	ld	a,(LIST+2)
times10:
	ld	l,a
	ld	h,0
	add	hl,hl
	ld	d,h
	ld	e,l
	add	hl,hl
	add	hl,hl
	add	hl,de
	ret

draw_list:
	ld	a,A_BODY
	call	scr_cls
	ld	hl,s_title
	call	draw_title
	ld	bc,1*256+0		; "dizzy: 11-20 of 49"
	call	scr_at
	ld	a,A_HINT
	ld	(scr_attr),a
	ld	hl,field
	ld	b,14
	call	print_z
	ld	hl,s_colon
	call	scr_print
	call	page_base
	inc	hl
	call	print_num
	ld	a,'-'
	call	scr_putc
	call	page_base
	ld	a,(LIST+3)
	ld	e,a
	ld	d,0
	add	hl,de
	call	print_num
	ld	hl,s_of
	call	scr_print
	ld	hl,(LIST)
	call	print_num
	xor	a
	ld	(row_i),a
.entry:
	ld	a,(row_i)
	ld	hl,LIST+3
	cp	(hl)
	jr	nc,.keys
	ld	c,0
	ld	hl,sel
	cp	(hl)
	jr	nz,.draw
	ld	c,1
.draw:
	call	draw_entry
	ld	hl,row_i
	inc	(hl)
	jr	.entry
.keys:
	ld	hl,s_keys_list
	jp	hint

; draw_entry: result A of the page on its two rows; C = 1: selected.
;   Title
;    1987 Publisher               DENIED
draw_entry:
	ld	(cur_i),a
	ld	a,c
	ld	(cur_sel),a
	ld	a,(cur_i)
	call	rec_at
	ld	(cur_rec),hl
	ld	a,(cur_i)
	add	a,a
	add	a,ROW_LIST
	ld	(cur_row),a
	ld	b,a
	ld	c,A_ITEM
	call	row_start
	ld	hl,(cur_rec)
	ld	de,6
	add	hl,de
	ld	b,32
	call	print_lstr
	ld	(cur_pub),hl
	; the second row: year, publisher, and a tag if it can't be loaded
	ld	a,(cur_row)
	inc	a
	ld	b,a
	ld	c,A_HINT
	call	row_start
	ld	a,(cur_row)
	inc	a
	ld	b,a
	ld	c,1
	call	scr_at
	ld	a,32
	ld	(cur_lim),a
	ld	hl,0
	ld	(cur_tag),hl
	ld	hl,(cur_rec)
	ld	de,5
	add	hl,de
	ld	a,(hl)
	call	avail_tag
	jr	z,.year
	ld	(cur_tag),hl
	ld	a,c
	ld	(cur_tattr),a
	call	strlen
	ld	b,a
	ld	a,31			; the publisher stops a space before it
	sub	b
	ld	(cur_lim),a
.year:
	ld	hl,(cur_rec)
	inc	hl
	inc	hl
	inc	hl
	call	print_year
	ld	a,(scr_col)
	ld	b,a
	ld	a,(cur_lim)
	sub	b
	ld	b,a
	ld	hl,(cur_pub)
	call	print_lstr
	ld	hl,(cur_tag)
	ld	a,h
	or	l
	ret	z
	call	strlen
	ld	b,a
	ld	a,32
	sub	b
	ld	c,a
	ld	a,(cur_row)
	inc	a
	ld	b,a
	ld	a,(cur_sel)
	or	a
	ld	a,(cur_tattr)
	jr	z,.tag
	ld	a,A_SEL
.tag:
	ld	hl,(cur_tag)
	jp	text_at

; row_start: clear row B in attribute C (A_SEL if cur_sel), text in it.
row_start:
	ld	a,(cur_sel)
	or	a
	ld	a,c
	jr	z,.set
	ld	a,A_SEL
.set:
	jp	scr_clear_row		; (sets scr_attr, cursor to column 0)

; rec_at: HL = result A's record in LIST.
rec_at:
	ld	hl,LIST+4
	or	a
	ret	z
	ld	b,a
.skip:
	ld	de,6			; id, year, availability
	add	hl,de
	call	skip_str		; title
	call	skip_str		; publisher
	djnz	.skip
	ret

; skip_str: HL past a length-prefixed string. Changes only A and HL.
skip_str:
	ld	a,(hl)
	inc	hl
	add	a,l
	ld	l,a
	ret	nc
	inc	h
	ret

; avail_tag: A = availability -> NZ: HL = its short tag, C = its colour;
; Z: none (available, or not known).
avail_tag:
	ld	c,A_ERR
	ld	hl,s_t_denied
	cp	1
	jr	z,.yes
	ld	c,A_MSG
	ld	hl,s_t_mia
	cp	2
	jr	z,.yes
	ld	hl,s_t_never
	cp	3
	jr	z,.yes
	xor	a
	ret
.yes:
	or	a			; 1-3: NZ
	ret

; ---- The details --------------------------------------------------------

; details_screen: the title in ENTRY; 6/7 choose a file, ENTER loads it.
; Returns on CAPS+1.
details_screen:
	call	parse_entry
	xor	a
	ld	(fsel),a
.draw:
	call	draw_details
.key:
	call	wait_key
	cp	K_EDIT
	ret	z
	ld	b,a
	ld	a,(e_nfiles)
	or	a
	jr	z,.key
	ld	a,b
	cp	K_DOWN
	jr	z,.down
	cp	'6'
	jr	z,.down
	cp	K_UP
	jr	z,.up
	cp	'7'
	jr	z,.up
	cp	K_ENTER
	jr	nz,.key
	call	file_path
	call	tape_screen
	jr	.draw
.down:
	ld	a,(fsel)
	inc	a
	ld	hl,e_nfiles
	cp	(hl)
	jr	nc,.key
	call	move_fsel
	jr	.key
.up:
	ld	a,(fsel)
	or	a
	jr	z,.key
	dec	a
	call	move_fsel
	jr	.key

move_fsel:
	push	af
	ld	a,(fsel)
	ld	c,0
	call	draw_file
	pop	af
	ld	(fsel),a
	ld	c,1
	call	draw_file
	jp	draw_comment

; parse_entry: the pointers into ENTRY, and a table of its files.
; [id:3][year:2][avail][title][publisher][machine][genre][files] files...
parse_entry:
	ld	hl,ENTRY+6
	ld	(e_title),hl
	call	skip_str
	ld	(e_pub),hl
	call	skip_str
	ld	(e_mach),hl
	call	skip_str
	ld	(e_genre),hl
	call	skip_str
	ld	a,(hl)
	inc	hl
	cp	FILES_MAX+1
	jr	c,.n
	ld	a,FILES_MAX
.n:
	ld	b,a
	ld	a,(ENTRY+5)		; never a file of a denied title
	cp	1
	jr	nz,.count
	ld	b,0
.count:
	ld	a,b
	ld	(e_nfiles),a
	or	a
	ret	z
	ld	de,files
.file:					; [format][size:3][year:2][publisher]
	ld	a,l			;   [comment][path]
	ld	(de),a
	inc	de
	ld	a,h
	ld	(de),a
	inc	de
	push	de
	ld	de,6
	add	hl,de
	pop	de
	call	skip_str
	call	skip_str
	call	skip_str
	djnz	.file
	ret

; file_at: HL = file A's record.
file_at:
	add	a,a
	ld	e,a
	ld	d,0
	ld	hl,files
	add	hl,de
	ld	a,(hl)
	inc	hl
	ld	h,(hl)
	ld	l,a
	ret

; draw_head: a clear screen with the title in ENTRY on rows 2-3.
draw_head:
	ld	a,A_BODY
	call	scr_cls
	ld	hl,s_title
	call	draw_title
	ld	bc,2*256+0
	call	scr_at
	ld	a,A_TITLE
	ld	(scr_attr),a
	ld	hl,(e_title)
	ld	b,(hl)
	inc	hl
	ld	a,b
	or	a
	ret	z
.char:
	ld	a,(hl)
	call	putc_wrap
	inc	hl
	djnz	.char
	ret

draw_details:
	call	draw_head
	ld	bc,4*256+0		; year, publisher
	call	scr_at
	ld	a,A_HINT
	ld	(scr_attr),a
	ld	hl,ENTRY+3
	call	print_year
	ld	a,(scr_col)
	neg
	add	a,32
	ld	b,a
	ld	hl,(e_pub)
	call	print_lstr
	ld	bc,5*256+0		; machine, genre
	call	scr_at
	ld	a,A_BODY
	ld	(scr_attr),a
	ld	hl,(e_mach)
	ld	b,32
	call	print_lstr
	ld	a,(hl)			; a genre?
	or	a
	jr	z,.avail
	ld	hl,(e_mach)
	ld	a,(hl)
	or	a
	jr	z,.genre
	ld	hl,s_comma
	call	scr_print
.genre:
	ld	a,(scr_col)
	neg
	add	a,32
	ld	b,a
	ld	hl,(e_genre)
	call	print_lstr
.avail:
	ld	a,(ENTRY+5)		; why it may not load (denied: below)
	ld	c,A_MSG
	ld	hl,s_l_mia
	cp	2
	jr	z,.say
	ld	hl,s_l_never
	cp	3
	jr	nz,.files
.say:
	ld	a,c
	ld	bc,6*256+0
	call	text_at
.files:
	ld	a,(ENTRY+5)
	cp	1
	jr	z,.denied
	ld	a,(e_nfiles)
	or	a
	jr	z,.none
	xor	a
	ld	(row_i),a
.file:
	ld	c,0
	ld	hl,fsel
	cp	(hl)
	jr	nz,.draw
	ld	c,1
.draw:
	call	draw_file
	ld	hl,row_i
	inc	(hl)
	ld	a,(hl)
	ld	hl,e_nfiles
	cp	(hl)
	jr	c,.file
	call	draw_comment
	ld	hl,s_keys_det
	jp	hint
.denied:
	ld	bc,ROW_FILES*256+0
	ld	a,A_ERR
	ld	hl,s_den1
	call	text_at
	ld	bc,(ROW_FILES+1)*256+0
	ld	a,A_ERR
	ld	hl,s_den2
	call	text_at
	jr	.back
.none:
	ld	bc,ROW_FILES*256+0
	ld	a,A_MSG
	ld	hl,s_nofiles
	call	text_at
.back:
	ld	hl,s_keys_back
	jp	hint

; draw_file: file A on its row; C = 1: selected.
;   TZX 1987 Code Masters        40K
draw_file:
	ld	(cur_i),a
	ld	a,c
	ld	(cur_sel),a
	ld	a,(cur_i)
	call	file_at
	ld	(cur_rec),hl
	ld	a,(cur_i)
	add	a,ROW_FILES
	ld	(cur_row),a
	ld	b,a
	ld	c,A_BODY
	call	row_start
	ld	hl,(cur_rec)
	ld	a,(hl)			; 1 tap, 2 tzx, 3 z80, 4 sna
	dec	a
	and	3
	ld	e,a
	add	a,a
	add	a,a
	add	a,e			; * 5
	ld	e,a
	ld	d,0
	ld	hl,s_fmts
	add	hl,de
	call	scr_print
	ld	hl,(cur_rec)
	ld	de,4
	add	hl,de
	call	print_year
	ld	a,(scr_col)
	neg
	add	a,COL_SIZE-1
	ld	b,a
	ld	hl,(cur_rec)
	ld	de,6
	add	hl,de
	call	print_lstr
	ld	a,(cur_row)
	ld	b,a
	ld	c,COL_SIZE
	call	scr_at
	ld	hl,(cur_rec)		; size in KB, rounded up: (size + 1023) >> 10
	inc	hl
	ld	a,(hl)
	inc	hl
	add	a,0xFF
	ld	a,(hl)
	inc	hl
	adc	a,3
	ld	c,a
	ld	a,(hl)
	adc	a,0
	ld	b,a
	srl	b
	rr	c
	srl	b
	rr	c
	ld	h,b
	ld	l,c
	call	print_num
	ld	a,'K'
	jp	scr_putc

; draw_comment: the chosen file's comment on ROW_COMMENT, or its file name.
draw_comment:
	ld	b,ROW_COMMENT
	ld	a,A_MSG
	call	scr_clear_row
	ld	a,(fsel)
	call	file_at
	ld	de,6
	add	hl,de
	call	skip_str		; publisher
	ld	a,(hl)
	or	a
	jr	z,.name
	ld	b,32
	jp	print_lstr
.name:
	inc	hl			; the path: what follows its last /
	ld	b,(hl)
	inc	hl
	ld	d,h
	ld	e,l
	ld	a,b
	or	a
	ret	z
.find:
	ld	a,(hl)
	inc	hl
	cp	'/'
	jr	nz,.next
	ld	d,h
	ld	e,l
.next:
	djnz	.find
	or	a
	sbc	hl,de			; its length
	ld	a,l
	ex	de,hl
	cp	33
	jr	c,.len
	ld	a,32
.len:
	or	a
	ret	z
	ld	b,a
.char:
	ld	a,(hl)
	call	scr_putc
	inc	hl
	djnz	.char
	ret

; file_path: the chosen file's path into path_buf, 0-terminated; HL = it.
file_path:
	ld	a,(fsel)
	call	file_at
	ld	de,6
	add	hl,de
	call	skip_str		; publisher
	call	skip_str		; comment
	ld	c,(hl)
	ld	b,0
	inc	hl
	ld	de,path_buf
	ld	a,c
	or	a
	jr	z,.end
	ldir
.end:
	xor	a
	ld	(de),a
	ld	hl,path_buf
	ret

; ---- Loading --------------------------------------------------------------

; tape_screen: fetch the tape at HL for the title in ENTRY, and offer it.
; Returns on CAPS+1 (ENTER loads it and never comes back).
tape_screen:
	push	hl
	call	draw_head
	ld	a,ROW_INFO
	ld	(err_row),a
	pop	hl
	call	load_tape
	jr	c,offer_tape
	ld	hl,s_keys_back
	call	hint
.wait:
	call	wait_key
	cp	K_EDIT
	ret	z
	cp	K_ENTER
	ret	z
	jr	.wait

; offer_tape: ENTER loads the tape fetched (never returns), CAPS+1 returns.
offer_tape:
	ld	hl,s_keys_load
	call	hint
.key:
	call	wait_key
	cp	K_ENTER
	jr	z,play
	cp	K_EDIT
	ret	z
	jr	.key

; Ask the modem to play the tape (no reply: the tape follows in ~1 s), then
; LOAD "" as if typed. A snapshot goes its own way (snap_go).
play:
	ld	a,(tape_fmt)
	cp	FMT_SNAP
	jp	z,snap_go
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

; snap_go: ask for the loader stub (S: [E:2] code), move it to E with the
; jumper and run it; it loads the snapshot and never comes back. E may be
; anywhere from 0x8000 up, this app and its stack included: the jumper runs
; in the printer buffer, uses no stack, and copies either way round (E and
; RX may overlap). An error goes back to the offer.
snap_go:
	ld	hl,req_snap
	ld	bc,2
	ld	e,RESP_SNAP
	call	ask
	jp	nc,offer_tape
	dec	bc			; the stub's length
	dec	bc
	di
	push	bc
	ld	hl,jumper
	ld	de,PRBUFF
	ld	bc,JUMPER_LEN
	ldir
	pop	bc
	ld	hl,RX+2
	ld	de,(RX)
	ld	ix,(RX)
	jp	PRBUFF

jumper:
	DISP	PRBUFF
	ld	a,e			; DE < HL: forwards
	sub	l
	ld	a,d
	sbc	a,h
	jr	c,.forward
	add	hl,bc			; else from the ends, backwards
	dec	hl
	ex	de,hl
	add	hl,bc
	dec	hl
	ex	de,hl
	lddr
	jp	(ix)
.forward:
	ldir
	jp	(ix)
	ENT
JUMPER_LEN	equ	$ - jumper
	ASSERT	JUMPER_LEN <= 0x40	; (snap.h SNAP_JUMPER_END)

; load_tape: send L with the address at HL (a /path gets spectrumcomputing's
; host in front), show the reply from ROW_INFO. Carry = a tape is ready;
; otherwise the error is shown at err_row.
load_tape:
	push	hl
	ld	bc,ROW_INFO*256+0
	ld	a,A_MSG
	ld	hl,s_fetching
	call	text_at
	pop	hl
	ld	de,req			; the request: 0x05 'L' url 0
	ld	a,SVC_TAPE
	ld	(de),a
	inc	de
	ld	a,'L'
	ld	(de),a
	inc	de
	ld	a,(hl)
	cp	'/'			; a path: on spectrumcomputing.co.uk
	jr	nz,.copy
	push	hl
	ld	hl,s_host
	call	copy_str
	pop	hl
.copy:
	call	copy_str
	xor	a
	ld	(de),a
	inc	de
	call	req_len
	ld	hl,req
	ld	e,RESP_TAPE
	call	ask
	ret	nc
	ld	(name_end),bc
	call	clear_info
	; [format][blocks:2][seconds:2][stops] name
	ld	bc,ROW_INFO*256+0
	call	scr_at
	ld	a,A_TITLE
	ld	(scr_attr),a
	ld	hl,RX+6
	ld	bc,(name_end)
	ld	a,c
	sub	6
	jr	c,.no_name
	jr	z,.no_name
	cp	33
	jr	c,.name_len
	ld	a,32
.name_len:
	ld	b,a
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
	ld	a,(RX)
	ld	(tape_fmt),a
	cp	2
	jr	nz,.snap
	ld	hl,s_tzx
.snap:
	cp	FMT_SNAP
	jr	nz,.kind
	ld	hl,s_snap
	call	scr_print
	jr	.time
.kind:
	call	scr_print
	ld	hl,(RX+1)		; blocks
	call	print_num
	ld	hl,s_blocks
	call	scr_print
.time:
	ld	hl,(RX+3)		; seconds -> m:ss
	ld	de,60
	call	divide			; HL = minutes, A = seconds
	push	af
	call	print_num
	ld	a,':'
	call	scr_putc
	pop	af
	call	scr_dec2
	ld	a,(RX+5)		; stops: a multi-load game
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

; ---- Helpers -------------------------------------------------------------

; ask: send the request at HL, BC bytes, and receive the reply into RX.
; Carry: a reply of type E came, BC bytes. Otherwise the modem's error (or
; the link's) is shown at err_row.
ask:
	ld	a,e
	ld	(want),a
	call	link_request
	ld	ix,RX
	ld	de,RX_SIZE
	call	link_receive
	jr	nc,.link
	ld	hl,want
	cp	(hl)
	scf
	ret	z
	cp	RESP_ERROR
	jp	nz,bad_reply
	ld	a,b			; [code] text
	or	c
	jp	z,bad_reply
	dec	bc
	ld	hl,RX+1
	call	show_error
	or	a
	ret
.link:
	ld	hl,s_link_err
	call	strlen
	ld	b,0
	ld	c,a
	call	show_error
	or	a
	ret

; req_len: BC = DE - req (the request's length, DE at its end).
req_len:
	ld	h,d
	ld	l,e
	ld	de,req
	or	a
	sbc	hl,de
	ld	b,h
	ld	c,l
	ret

; show_error: HL = text, BC = its length (up to 64 shown), at err_row and
; the row after it.
show_error:
	push	hl
	push	bc
	ld	a,(err_row)
	ld	b,a
	ld	a,A_BODY
	call	scr_clear_row
	ld	a,(err_row)
	inc	a
	ld	b,a
	ld	a,A_BODY
	call	scr_clear_row
	ld	a,(err_row)
	ld	b,a
	ld	c,0
	call	scr_at
	ld	a,A_ERR
	ld	(scr_attr),a
	pop	bc
	pop	hl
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

; hint: HL = text on ROW_HINT, in A_HINT; hint_msg: in A_MSG.
hint_msg:
	ld	a,A_MSG
	jr	hint_a
hint:
	ld	a,A_HINT
hint_a:
	push	hl
	ld	b,ROW_HINT
	call	scr_clear_row
	pop	hl
	jp	scr_print

; print_lstr: print the length-prefixed string at HL, at most B characters.
; HL ends after the whole string.
print_lstr:
	ld	a,(hl)
	inc	hl
	ld	c,a
	push	hl
	cp	b
	jr	nc,.print		; longer than B: B of it
	ld	b,a
.print:
	ld	a,b
	or	a
	jr	z,.done
.char:
	ld	a,(hl)
	call	scr_putc		; (keeps BC, HL)
	inc	hl
	djnz	.char
.done:
	pop	hl
	ld	b,0
	add	hl,bc
	ret

; print_z: print the 0-terminated text at HL, at most B characters.
print_z:
	ld	a,(hl)
	or	a
	ret	z
	call	scr_putc
	inc	hl
	djnz	print_z
	ret

; print_year: the year at HL (2 bytes) and a space; nothing if 0.
print_year:
	ld	a,(hl)
	inc	hl
	ld	h,(hl)
	ld	l,a
	or	h
	ret	z
	call	print_num
	ld	a,' '
	jp	scr_putc

; strlen: A = the length of the 0-terminated text at HL (HL kept).
strlen:
	push	hl
	ld	c,0
.char:
	ld	a,(hl)
	or	a
	jr	z,.done
	inc	hl
	inc	c
	jr	.char
.done:
	ld	a,c
	pop	hl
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
s_ask:		db	"Search ZXDB, or a tape address:",0
s_ask2:		db	"(/path: on spectrumcomputing)",0
s_keys_edit:	db	"ENTER search  CAPS+1 back",0
s_keys_load:	db	"ENTER load  CAPS+1 back",0
s_keys_list:	db	"6/7 ENTER N/M page CAPS+1 back",0
s_keys_det:	db	"6/7 file ENTER load CAPS+1 back",0
s_keys_back:	db	"CAPS+1 back",0
s_searching:	db	"Searching ZXDB...",0
s_opening:	db	"Fetching the details...",0
s_fetching:	db	"Fetching the file...",0
s_nomatch:	db	"No matches.",0
s_bad:		db	"Bad reply from the modem",0
s_link_err:	db	"No reply from the modem",0
s_den1:		db	"Distribution denied: the rights",0
s_den2:		db	"holders don't allow downloads.",0
s_nofiles:	db	"No tape or snapshot files.",0
s_l_mia:	db	"Missing: no copy known",0
s_l_never:	db	"Never released",0
s_t_denied:	db	"DENIED",0
s_t_mia:	db	"MIA",0
s_t_never:	db	"UNRELEASED",0
s_colon:	db	": ",0
s_of:		db	" of ",0
s_comma:	db	", ",0
s_http:		db	"http",0
s_fmts:		db	"TAP ",0,"TZX ",0,"Z80 ",0,"SNA ",0
s_snap:		db	"48K snapshot, ",0
s_tap:		db	"TAP, ",0
s_tzx:		db	"TZX, ",0
s_blocks:	db	" blocks, ",0
s_stops:	db	"Multi-load: at each stop, press",0
s_stops2:	db	"PLAY on the modem to go on.",0
s_host:		db	"https://spectrumcomputing.co.uk",0

req_play:	db	SVC_TAPE,'P'
req_snap:	db	SVC_TAPE,'S'
tape_fmt:	db	0
req:		ds	2+31+PATH_MAX+1	; a request: the longest is L with a path
field:		ds	URL_MAX+1
path_buf:	ds	PATH_MAX+1
name_end:	dw	0
want:		db	0
err_row:	db	ROW_INFO
sel:		db	0		; the chosen result
new_page:	db	0
row_i:		db	0
cur_i:		db	0		; draw_entry, draw_file
cur_sel:	db	0
cur_row:	db	0
cur_rec:	dw	0
cur_pub:	dw	0
cur_tag:	dw	0
cur_tattr:	db	0
cur_lim:	db	0
fsel:		db	0		; the chosen file
e_title:	dw	0		; into ENTRY
e_pub:		dw	0
e_mach:		dw	0
e_genre:	dw	0
e_nfiles:	db	0
files:		ds	2*FILES_MAX	; each file's record in ENTRY

app_end:
	SAVEBIN	"zxdb.bin", APP_ADDR, app_end - APP_ADDR

; Not loaded: the reply buffer and the details, after the code.
RX		equ	app_end
ENTRY		equ	RX + RX_SIZE
	ASSERT	ENTRY + ENTRY_SIZE <= APP_END
