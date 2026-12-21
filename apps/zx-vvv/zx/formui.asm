; formui.asm - zx-vvv's form fields in use (M8b): ENTER on a focused field.
;
;   text, password  typed into in place, in the box, with the G field's keys:
;                   ENTER keep, CAPS+1 cancel, CAPS+3 clear, CAPS+5/8 move,
;                   CAPS+0 delete (a password shows *)
;   area            an editor over the page: ENTER new line, CAPS+1 done,
;                   CAPS+3 cancel
;   check           ticked or not
;   radio           chosen; the others with its name in its form are not
;   select          a menu of its options: 6/7 move, ENTER chooses, CAPS+1 back
;   reset           the form's fields as the page has them
;   submit          the form is sent (M8c): its fields' name=value pairs,
;                   in page order, encoded; GET or POST by the modem's P
;
; What changes goes to the value store (forms.asm), so every redraw shows
; it, until the page is left. Radio groups and reset need to see a whole
; form: a forms pass (render_forms) calls form_hook for every field of the
; page with its form's number.

OP_FIND		equ	1		; form_hook: field fu_target's form and name
OP_RADIO	equ	2		;   fu_target chosen in its radio group
OP_RESET	equ	3		;   form fu_form's changes forgotten
OP_COLLECT	equ	4		;   form fu_form's data, for sending
REQ_HEAD	equ	320		; room before the data for the P header
REQ_LIMIT	equ	4096		; the modem's request limit (firmware 0.9)
ACC_LEN		equ	s_refuse - s_accept	; (each with its 0)
REF_LEN		equ	s_address - s_refuse
ED_TOP		equ	3		; the area editor's first box row
ED_ROWS		equ	17		;   and how many
MN_TOP		equ	3		; the select menu's first row
MN_ROWS		equ	17
NAME_KEEP	equ	64		; a radio name's characters compared

; key_field: ENTER on the focused field.
key_field:
	ld	hl,(focus)
	ld	(find_no),hl
	ld	hl,(page_no)
	call	render_find		; fl_*, cur_*, url_buf: this field, now
	jp	nc,main_loop
	ld	hl,(fld_id)
	ld	(fu_id),hl
	ld	a,(fl_type)
	cp	FT_CHECK
	jr	z,fu_check
	cp	FT_RADIO
	jr	z,fu_radio
	cp	FT_SELECT
	jp	z,fu_select
	cp	FT_SUBMIT
	jp	z,fu_submit
	cp	FT_RESET
	jp	z,fu_reset
	cp	FT_AREA
	jp	z,fu_area
	jp	fu_text

; ---- check, radio, reset, submit -------------------------------------------

fu_check:
	ld	a,(cur_on)
	xor	1
	ld	(fu_byte),a
	ld	a,FK_ON
	call	fu_store_byte
	jp	nc,fu_noroom
	; fall through

; fu_redraw: the focused field's rows again, then the keys.
fu_redraw:
	call	dirty_clear
	ld	hl,(focus)
	call	dirty_mark
	call	show_rows
	jp	main_loop

fu_noroom:
	call	show_page
	ld	hl,s_noroom
	call	status_error
	jp	main_loop

; fu_store_byte: field fu_id's record: kind A, the byte fu_byte. Carry: kept.
fu_store_byte:
	ld	hl,(fu_id)
	ld	de,fu_byte
	ld	b,1
	jp	fs_set

fu_radio:
	ld	a,(cur_on)
	or	a
	jp	nz,main_loop		; already the one
	call	fu_find_form		; its form and name
	call	dirty_clear
	xor	a
	ld	(fu_full),a
	ld	a,OP_RADIO		; every radio of the group: on or off
	ld	(fu_op),a
	call	render_forms
	ld	a,(fu_full)
	or	a
	jp	nz,fu_noroom
	call	show_rows
	jp	main_loop

fu_reset:
	call	fu_find_form
	ld	a,OP_RESET
	ld	(fu_op),a
	call	render_forms
	call	show_page		; any of the form's fields may change
	jp	main_loop

; fu_submit: send the form. Its data is collected into the page buffer
; after the value store, then the P request's header goes right in front:
; [01 'P' flags max:2 method] url 0 accept 0 refuse 0 data. The reply is a
; page like any other (fetch_reply); this page's values go with it.
fu_submit:
	call	fu_find_form		; fu_form; fu_target = this button
	ld	hl,(fs_top)
	ld	de,REQ_HEAD
	add	hl,de
	ld	(fu_data),hl
	ld	(fu_out),hl
	ex	de,hl
	ld	hl,APP_END-16		; a little room at least
	or	a
	sbc	hl,de
	jp	c,fu_noroom
	xor	a
	ld	(fu_full),a
	ld	(fu_haspw),a
	ld	(fu_meth),a
	ld	(input),a		; the form's address (none: the page's)
	inc	a
	ld	(fu_first),a
	ld	a,OP_COLLECT
	ld	(fu_op),a
	call	render_forms
	ld	a,(fu_full)
	or	a
	jp	nz,.big
	ld	hl,cur_url		; the address, resolved against the page
	ld	de,input
	call	url_resolve
	cp	URL_SAME
	jr	nz,.r
	ld	hl,cur_url		; none: the page's own
	ld	de,url_out
	call	u_strcpy
	xor	a
.r:
	or	a
	jp	nz,.cant
	ld	hl,url_out		; the header's length
	call	u_strlen
	ld	hl,6+1+ACC_LEN+REF_LEN
	add	hl,bc
	ex	de,hl
	ld	hl,(fu_data)
	or	a
	sbc	hl,de
	ld	(fu_req),hl
	ex	de,hl			; DE: write the header there
	ld	a,0x01			; the http service, P
	ld	(de),a
	inc	de
	ld	a,'P'
	ld	(de),a
	inc	de
	ld	a,HTTP_ASCII|HTTP_ONE|HTTP_PROG
	ld	(de),a
	inc	de
	ld	a,PAGE_MAX & 0xFF
	ld	(de),a
	inc	de
	ld	a,PAGE_MAX >> 8
	ld	(de),a
	inc	de
	ld	a,(fu_meth)
	ld	(de),a
	inc	de
	ld	hl,url_out
	call	u_strcpy
	inc	de
	ld	hl,s_accept
	call	u_strcpy
	inc	de
	ld	hl,s_refuse
	call	u_strcpy		; its 0 ends the field: the data follows
	ld	hl,(fu_out)		; the whole request's length
	ld	de,(fu_req)
	or	a
	sbc	hl,de
	ld	(fu_rlen),hl
	ld	de,REQ_LIMIT+1
	or	a
	sbc	hl,de
	jr	nc,.big
	ld	a,(fu_meth)		; GET with a password: the page it gets
	or	a			; won't be kept in the history
	jr	nz,.send
	ld	a,(fu_haspw)
	ld	(next_nohist),a
.send:
	call	status_loading
	ld	hl,(fu_req)
	ld	bc,(fu_rlen)
	call	link_request
	call	fetch_reply
	jp	main_loop
.big:
	ld	hl,s_formbig
	call	status_error
	jp	main_loop
.cant:
	ld	hl,s_formaddr
	call	status_error
	jp	main_loop

; form_open: the renderer, in a forms pass, at a ":::form METHOD URL" line
; (fm_no is its number): for the form being sent, its method and address.
form_open:
	ld	a,(fu_op)
	cp	OP_COLLECT
	ret	nz
	ld	a,(fm_no)
	ld	hl,fu_form
	cp	(hl)
	ret	nz
	ld	l,3			; after ":::": "form", the method, the URL
	call	next_token
	ret	c
	ld	a,(tk_e)
	ld	l,a
	call	next_token		; the method
	ret	c
	ld	a,(tk_e)
	push	af
	ld	de,w_post
	call	tok_is
	jr	nz,.get
	ld	a,1
	ld	(fu_meth),a
.get:
	pop	af
	ld	l,a
	call	next_token		; the address
	ret	c
	ld	a,(tk_s)
	ld	l,a
	ld	h,linebuf>>8
	ld	a,(tk_e)
	sub	l
	ld	c,a
	ld	b,0
	ld	de,input
	or	a
	jr	z,.z
	ldir
.z:
	xor	a
	ld	(de),a
	ret

; fu_find_form: fu_form, fu_name = field fu_id's form and name.
fu_find_form:
	ld	hl,(fu_id)
	ld	(fu_target),hl
	ld	a,OP_FIND
	ld	(fu_op),a
	jp	render_forms

; form_hook: the renderer's forms pass shows every field here (fl_*,
; fld_id: 0xFFFF for a hidden one, fm_no: its form, from 1).
form_hook:
	ld	a,(fu_op)
	cp	OP_FIND
	jr	nz,.radio
	ld	hl,(fld_id)
	ld	de,(fu_target)
	or	a
	sbc	hl,de
	ret	nz
	ld	a,(fm_no)
	ld	(fu_form),a
	ld	a,(fl_ns)		; its name, for the radio group
	ld	l,a
	ld	h,linebuf>>8
	ld	a,(fl_ne)
	sub	l
	ld	(fu_nlen),a
	cp	NAME_KEEP+1
	jr	c,.nc
	ld	a,NAME_KEEP
.nc:
	ld	c,a
	ld	b,0
	ld	de,fu_name
	or	a
	jr	z,.nd
	ldir
.nd:
	jp	render_abort		; found: the pass can stop
.radio:
	cp	OP_RADIO
	jr	nz,.reset
	ld	a,(fl_type)
	cp	FT_RADIO
	ret	nz
	call	fu_same_form
	ret	nz
	ld	a,(fl_ns)		; the same name?
	ld	l,a
	ld	h,linebuf>>8
	ld	a,(fl_ne)
	sub	l
	ld	b,a
	ld	a,(fu_nlen)
	cp	b
	ret	nz
	or	a
	jr	z,.same
	cp	NAME_KEEP+1
	jr	c,.cn
	ld	a,NAME_KEEP
.cn:
	ld	b,a
	ld	de,fu_name
.cmp:
	ld	a,(de)
	cp	(hl)
	ret	nz
	inc	hl
	inc	de
	djnz	.cmp
.same:
	ld	hl,(fld_id)		; on for the chosen one, off for the rest
	ld	de,(fu_target)
	or	a
	sbc	hl,de
	ld	a,0
	jr	nz,.off
	inc	a
.off:
	ld	(fu_byte),a
	ld	hl,(fld_id)
	ld	(fu_id),hl
	ld	a,FK_ON
	call	fu_store_byte
	jr	c,.kept
	ld	a,1
	ld	(fu_full),a
.kept:
	ld	hl,(fld_id)		; its rows, if it is on this screen
	jp	dirty_mark
.reset:
	cp	OP_RESET
	jr	nz,.collect
	call	fu_same_form
	ret	nz
	ld	hl,(fld_id)
	ld	a,h
	and	l
	inc	a
	ret	z			; hidden: nothing to forget
	jp	fs_delete
.collect:				; a field of the form being sent: its pair
	cp	OP_COLLECT
	ret	nz
	call	fu_same_form
	ret	nz
	ld	a,(fl_type)
	cp	FT_RESET
	ret	z			; sends nothing
	cp	FT_PASSWORD
	jr	nz,.np
	ld	(fu_haspw),a		; (non-zero)
.np:
	cp	FT_SUBMIT
	jr	nz,.ns
	ld	hl,(fld_id)		; only the pressed button
	ld	de,(fu_target)
	or	a
	sbc	hl,de
	ret	nz
	jr	.pagev
.ns:
	cp	FT_HIDDEN
	jr	z,.pagev
	cp	FT_CHECK
	jr	z,.onoff
	cp	FT_RADIO
	jr	z,.onoff
	cp	FT_SELECT
	jr	nz,.typed
	ld	a,(sel_vlen)		; the chosen option's value
	or	a
	ret	z			; no options: nothing
	ld	b,a
	ld	hl,sel_val
	jp	fu_pair
.typed:					; text, password, area: the value now
	ld	hl,(cur_vp)
	ld	a,(cur_vl)
	ld	b,a
	jp	fu_pair
.onoff:					; check, radio: when on, value= or "on"
	ld	a,(cur_on)
	or	a
	ret	z
	ld	a,(fl_vs)
	or	a
	jr	nz,.pagev
	ld	hl,s_on
	ld	b,2
	jp	fu_pair
.pagev:					; the page's value= (none: empty)
	ld	a,(fl_vs)
	ld	l,a
	ld	h,linebuf>>8
	ld	a,(fl_ve)
	sub	l
	ld	b,a
	jp	fu_pair

; fu_pair: "&name=value" (no "&" before the first) into the data, the
; name from the field line, the value B characters at HL, both encoded.
fu_pair:
	push	hl
	push	bc
	ld	a,(fu_first)
	or	a
	ld	a,'&'
	call	z,fu_raw
	xor	a
	ld	(fu_first),a
	ld	a,(fl_ns)
	ld	l,a
	ld	h,linebuf>>8
	ld	a,(fl_ne)
	sub	l
	ld	b,a
	call	fu_enc
	ld	a,'='
	call	fu_raw
	pop	bc
	pop	hl
	; fall through

; fu_enc: B characters at HL, application/x-www-form-urlencoded: letters,
; digits and - _ . * as they are, a space as +, a line break (an area's)
; as %0D%0A, the rest as %XX.
fu_enc:
	ld	a,b
	or	a
	ret	z
.l:
	ld	a,(hl)
	inc	hl
	push	hl
	push	bc
	call	fu_char
	pop	bc
	pop	hl
	djnz	.l
	ret

fu_char:
	cp	10
	jr	nz,.sp
	ld	a,13
	call	fu_hex
	ld	a,10
	jr	fu_hex
.sp:
	cp	' '
	jr	nz,.al
	ld	a,'+'
	jr	fu_raw
.al:
	ld	c,a
	cp	'0'
	jr	c,.mark
	cp	'9'+1
	jr	c,.raw
	cp	'A'
	jr	c,.hex
	cp	'Z'+1
	jr	c,.raw
	cp	'a'
	jr	c,.under
	cp	'z'+1
	jr	c,.raw
	jr	.hex
.under:
	cp	'_'
	jr	z,.raw
	jr	.hex
.mark:
	cp	'-'
	jr	z,.raw
	cp	'.'
	jr	z,.raw
	cp	'*'
	jr	z,.raw
.hex:
	ld	a,c
	jr	fu_hex
.raw:
	ld	a,c
	; fall through

; fu_raw: byte A into the data (if there is room; else fu_full).
fu_raw:
	ld	hl,(fu_out)
	ld	de,APP_END
	push	hl
	or	a
	sbc	hl,de
	pop	hl
	jr	nc,.full
	ld	(hl),a
	inc	hl
	ld	(fu_out),hl
	ret
.full:
	ld	a,1
	ld	(fu_full),a
	ret

; fu_hex: byte A as %XX.
fu_hex:
	push	af
	ld	a,'%'
	call	fu_raw
	pop	af
	push	af
	rrca
	rrca
	rrca
	rrca
	call	.d
	pop	af
.d:
	and	15
	add	a,'0'
	cp	'9'+1
	jr	c,fu_raw
	add	a,'A'-'9'-1
	jr	fu_raw

; fu_same_form: Z if this field is in form fu_form.
fu_same_form:
	ld	a,(fm_no)
	ld	hl,fu_form
	cp	(hl)
	ret

; ---- select: the menu ----------------------------------------------------------

fu_select:
	ld	hl,(line_start)		; the select line (render_find ended there)
	ld	(fu_line),hl
	ld	a,(sel_cidx)
	ld	(mn_sel),a
	xor	a
	ld	(mn_top),a
	ld	(mn_n),a
	ld	hl,(fu_line)		; how many options
	call	sel_opt_start
.count:
	call	sel_opt_next
	jr	nc,.counted
	ld	hl,mn_n
	inc	(hl)
	jr	nz,.count
	dec	(hl)			; (255 at most)
.counted:
	ld	a,(mn_n)
	or	a
	jp	z,main_loop		; no options: nothing to choose
	ld	hl,mn_sel		; the chosen one must be one of them
	cp	(hl)
	jr	z,.first
	jr	nc,.ok
.first:
	ld	(hl),0
.ok:
	call	fu_clear_area
	ld	bc,1*256+1
	ld	a,A_MSG
	ld	hl,s_choose
	call	text_at
	ld	bc,22*256+1
	ld	a,A_HINT
	ld	hl,s_mnkeys
	call	text_at
.view:
	ld	a,(mn_top)		; the chosen one in view
	ld	b,a
	ld	a,(mn_sel)
	cp	b
	jr	nc,.below
	ld	(mn_top),a
	jr	.draw
.below:
	sub	b
	cp	MN_ROWS
	jr	c,.draw
	ld	a,(mn_sel)
	sub	MN_ROWS-1
	ld	(mn_top),a
.draw:
	call	mn_draw
.key:
	call	wait_key
	cp	'6'
	jr	z,.down
	cp	K_DOWN
	jr	z,.down
	cp	'7'
	jr	z,.up
	cp	K_UP
	jr	z,.up
	cp	K_ENTER
	jr	z,.pick
	cp	K_EDIT
	jr	nz,.key
	call	show_page		; back, nothing chosen
	jp	main_loop
.down:
	ld	a,(mn_sel)
	inc	a
	ld	hl,mn_n
	cp	(hl)
	jr	nc,.key
	ld	(mn_sel),a
	jr	.view
.up:
	ld	a,(mn_sel)
	or	a
	jr	z,.key
	dec	a
	ld	(mn_sel),a
	jr	.view
.pick:
	ld	a,(mn_sel)
	ld	(fu_byte),a
	ld	a,FK_SEL
	call	fu_store_byte
	jp	nc,fu_noroom
	call	show_page
	jp	main_loop

; mn_draw: the menu's rows, the chosen one highlighted.
mn_draw:
	ld	hl,(fu_line)
	call	sel_opt_start
	xor	a
	ld	(mn_i),a
.l:
	call	sel_opt_next
	ret	nc
	ld	a,(mn_top)
	ld	b,a
	ld	a,(mn_i)
	sub	b
	jr	c,.next			; above the view
	cp	MN_ROWS
	ret	nc			; below it
	add	a,MN_TOP
	ld	b,a
	ld	a,(mn_i)
	ld	hl,mn_sel
	cp	(hl)
	ld	a,A_BODY
	jr	nz,.at
	ld	a,A_SEL
.at:
	call	scr_clear_row		; (the row in that colour, cursor at 0)
	ld	a,' '
	call	scr_putc
	ld	a,' '			; (scr_putc doesn't keep A)
	call	scr_putc
	ld	hl,(lab_len)		; the label's first characters
	ld	a,h
	or	a
	ld	a,CAP_MAX
	jr	nz,.n
	ld	a,l
	cp	CAP_MAX+1
	jr	c,.n
	ld	a,CAP_MAX
.n:
	ld	b,a
	or	a
	jr	z,.next
	ld	hl,cap_buf
.c:
	ld	a,(hl)
	cp	NBSP
	jr	nz,.p
	ld	a,' '
.p:
	call	scr_putc
	inc	hl
	djnz	.c
.next:
	ld	hl,mn_i
	inc	(hl)
	jr	.l

; fu_clear_area: rows 1-22 cleared, for the menu and the area editor.
fu_clear_area:
	ld	b,1
.l:
	push	bc
	ld	a,A_BODY
	call	scr_clear_row
	pop	bc
	inc	b
	ld	a,b
	cp	23
	jr	c,.l
	ret

; ---- text, password: in the box ---------------------------------------------

fu_text:
	ld	hl,(focus)		; where the box is: its link run
	call	run_has
	jp	nc,main_loop
	inc	hl
	inc	hl
	ld	a,(hl)
	ld	(ed_row),a
	inc	hl
	ld	a,(hl)
	inc	a			; inside the "["
	ld	(ed_col),a
	inc	hl
	ld	a,(hl)
	sub	2
	jp	z,main_loop		; (no room inside: can't be)
	jp	c,main_loop
	ld	(ed_w),a
	call	fu_value_in
	ld	a,(fl_type)
	cp	FT_PASSWORD
	ld	a,0
	jr	nz,.m
	inc	a
.m:
	ld	(ed_mask),a
	ld	a,(ed_row)		; the box's colours, as drawn (field-sel)
	ld	l,a
	ld	h,0
	add	hl,hl
	add	hl,hl
	add	hl,hl
	add	hl,hl
	add	hl,hl
	ld	a,(ed_col)
	ld	e,a
	ld	d,0x58
	add	hl,de
	ld	a,(hl)
	and	0x7F
	ld	(ed_attr),a
	call	swap_attr
	ld	(ed_cattr),a
	ld	b,STATUS_ROW		; the keys, on the status line meanwhile
	ld	a,A_STATUS
	call	scr_clear_row
	ld	hl,s_edkeys
	call	scr_print
	ld	hl,ed_line_draw
	call	ed_line
	jr	nc,.done		; cancelled
	ld	a,(ed_len)
	ld	b,a
	ld	hl,(fu_id)
	ld	de,input
	ld	a,FK_TEXT
	call	fs_set
	jp	nc,fu_noroom
.done:
	jp	fu_redraw

; swap_attr: A = attribute A with ink and paper swapped.
swap_attr:
	ld	b,a
	and	7
	add	a,a
	add	a,a
	add	a,a
	ld	c,a
	ld	a,b
	rrca
	rrca
	rrca
	and	7
	or	c
	ld	c,a
	ld	a,b
	and	0xC0
	or	c
	ret

; fu_value_in: input, ed_len = the field's value now; the cursor at its end;
; ed_max = its max= (at most 255).
fu_value_in:
	ld	hl,(cur_vp)
	ld	a,(cur_vl)
	ld	(ed_len),a
	ld	(ed_cur),a
	ld	c,a
	ld	b,0
	ld	de,input
	or	a
	jr	z,.e
	ldir
.e:
	xor	a
	ld	(ed_off),a
	ld	(ed_top),a
	ld	hl,(fl_max)
	ld	a,h
	or	a
	ld	a,255
	jr	nz,.m
	ld	a,l
.m:
	ld	(ed_max),a
	ret

; ed_line: edit input (ed_len, ed_cur, ed_off, ed_max, ed_mask) with the
; line keys; HL = the routine that draws it (ed_line_draw: the box at
; ed_row, ed_col, ed_w cells; ad_draw: the G field). Carry: keep.
ed_line:
	ld	(ed_drawer),hl
.draw:
	call	.drawit
.key:
	call	wait_key
	cp	K_ENTER
	jr	z,.keep
	cp	K_EDIT
	jr	z,.cancel
	cp	K_TRUE_VIDEO
	jr	z,.clear
	call	ed_key
	jr	.draw
.keep:
	scf
	ret
.cancel:
	or	a
	ret
.clear:
	xor	a
	ld	(ed_len),a
	ld	(ed_cur),a
	ld	(ed_off),a
	jr	.draw
.drawit:
	ld	hl,(ed_drawer)
	jp	(hl)

; ed_line_draw: the box's cells: the text around the cursor ('*' for a
; password), '_' after it, the cursor's cell reversed.
ed_line_draw:
	ld	a,(ed_off)		; keep the cursor in view
	ld	b,a
	ld	a,(ed_cur)
	cp	b
	jr	nc,.nl
	ld	(ed_off),a
	jr	.v
.nl:
	sub	b
	ld	hl,ed_w
	cp	(hl)
	jr	c,.v
	ld	a,(ed_cur)
	sub	(hl)
	inc	a
	ld	(ed_off),a
.v:
	ld	c,0
.cell:
	ld	a,c
	ld	hl,ed_w
	cp	(hl)
	ret	nc
	push	bc
	ld	a,(ed_row)
	ld	b,a
	ld	a,(ed_col)
	add	a,c
	ld	c,a
	call	scr_at
	pop	bc
	ld	a,(ed_off)
	add	a,c
	ld	e,a			; E = the character's place
	ld	a,(ed_cur)
	cp	e
	ld	a,(ed_cattr)
	jr	z,.at
	ld	a,(ed_attr)
.at:
	ld	(scr_attr),a
	ld	a,(ed_len)
	cp	e
	jr	z,.blank
	jr	c,.blank
	ld	a,(ed_mask)
	or	a
	ld	a,'*'
	jr	nz,.put
	ld	a,e
	push	bc
	call	ed_ptr
	ld	a,(hl)
	pop	bc
	jr	.put
.blank:
	ld	a,'_'
.put:
	call	scr_putc
	inc	c
	jr	.cell

; ed_key: the editing keys both editors share: CAPS+0 delete, CAPS+5/8
; move, CAPS+2 caps lock, and printable characters.
ed_key:
	cp	K_DELETE
	jr	z,ed_del
	cp	K_LEFT
	jr	z,.left
	cp	K_RIGHT
	jr	z,.right
	cp	K_CAPS_LOCK
	jr	z,.caps
	cp	32
	ret	c
	cp	127
	ret	nc
	jr	ed_ins
.left:
	ld	a,(ed_cur)
	or	a
	ret	z
	dec	a
	ld	(ed_cur),a
	ret
.right:
	ld	a,(ed_len)
	ld	b,a
	ld	a,(ed_cur)
	cp	b
	ret	nc
	inc	a
	ld	(ed_cur),a
	ret
.caps:
	ld	hl,FLAGS2
	ld	a,(hl)
	xor	8
	ld	(hl),a
	ret

; ed_ins: character A into input at the cursor (if there is room).
ed_ins:
	ld	(ed_tmp),a
	ld	a,(ed_max)
	ld	b,a
	ld	a,(ed_len)
	cp	b
	ret	nc			; full
	ld	b,a
	ld	a,(ed_cur)
	ld	c,a
	ld	a,b
	sub	c			; len - cur characters move up by one
	jr	z,.ins
	ld	c,a
	ld	b,0
	ld	a,(ed_len)
	call	ed_ptr
	ld	d,h
	ld	e,l
	dec	hl
	lddr
.ins:
	ld	a,(ed_cur)
	call	ed_ptr
	ld	a,(ed_tmp)
	ld	(hl),a
	ld	hl,ed_len
	inc	(hl)
	ld	hl,ed_cur
	inc	(hl)
	ret

; ed_del: the character before the cursor goes.
ed_del:
	ld	a,(ed_cur)
	or	a
	ret	z
	dec	a
	ld	(ed_cur),a
	call	ed_ptr
	ld	d,h
	ld	e,l
	inc	hl
	ld	a,(ed_len)
	ld	b,a
	ld	a,(ed_cur)
	ld	c,a
	ld	a,b
	sub	c
	dec	a			; len - cur - 1 characters move down
	ld	c,a
	ld	b,0
	jr	z,.d
	ldir
.d:
	ld	hl,ed_len
	dec	(hl)
	ret

; ed_ptr: HL = input + A.
ed_ptr:
	ld	hl,input
	ld	e,a
	ld	d,0
	add	hl,de
	ret

; ---- area: an editor over the page ------------------------------------------

fu_area:
	call	fu_value_in
	xor	a
	ld	(ed_mask),a
	call	fu_clear_area
	ld	bc,1*256+1		; "[area] name", from render_find
	ld	a,A_MSG
	ld	hl,url_buf
	call	text_at
	ld	bc,21*256+1
	ld	a,A_HINT
	ld	hl,s_arkeys1
	call	text_at
	ld	bc,22*256+1
	ld	a,A_HINT
	ld	hl,s_arkeys2
	call	text_at
.draw:
	call	ed_area_draw
.key:
	call	wait_key
	cp	K_EDIT
	jr	z,.keep
	cp	K_TRUE_VIDEO
	jr	z,.cancel
	cp	K_ENTER
	jr	nz,.other
	ld	a,10			; a line break (sent as CR LF)
	call	ed_ins
	jr	.draw
.other:
	call	ed_key
	jr	.draw
.keep:
	ld	a,(ed_len)
	ld	b,a
	ld	hl,(fu_id)
	ld	de,input
	ld	a,FK_TEXT
	call	fs_set
	jp	nc,fu_noroom
.cancel:
	call	show_page
	jp	main_loop

; ed_area_draw: input as the page draws an area (area_line: lines of 30,
; or up to a break) in ED_ROWS boxes, scrolled so the cursor shows.
ed_area_draw:
	; where the cursor is: line ed_cl, column ed_cc
	ld	hl,input
	ld	(ea_p),hl
	ld	a,(ed_len)
	ld	(ea_b),a
	xor	a
	ld	(ea_pos),a
	ld	(ea_li),a
	ld	(ea_found),a
.p1:
	ld	a,(ea_b)
	or	a
	jr	z,.p1end
	ld	b,a
	ld	hl,(ea_p)
	call	area_line		; C characters, then HL, B after
	ld	(ea_p),hl
	ld	a,(ea_b)
	sub	b
	ld	d,a			; D = what the line took (break too)
	ld	a,b
	ld	(ea_b),a
	ld	a,(ea_found)
	or	a
	jr	nz,.p1adv
	ld	a,(ea_pos)
	add	a,d
	ld	e,a			; E = where the next line starts
	ld	a,(ed_cur)
	cp	e
	jr	c,.hit			; before it: on this line
	jr	nz,.p1adv
	ld	a,(ea_b)		; at it: the end of the last line, if that
	or	a			; didn't end with a break and isn't full
	jr	nz,.p1adv
	ld	a,d
	cp	c
	jr	nz,.p1adv
	ld	a,c
	cp	BOX_INNER
	jr	nc,.p1adv
.hit:
	ld	a,(ed_cur)
	ld	hl,ea_pos
	sub	(hl)
	ld	(ed_cc),a
	ld	a,(ea_li)
	ld	(ed_cl),a
	ld	a,1
	ld	(ea_found),a
.p1adv:
	ld	a,(ea_pos)
	add	a,d
	ld	(ea_pos),a
	ld	hl,ea_li
	inc	(hl)
	jr	.p1
.p1end:
	ld	a,(ea_found)
	or	a
	jr	nz,.col
	ld	a,(ea_li)		; after the last line: the start of a new one
	ld	(ed_cl),a
	xor	a
	ld	(ed_cc),a
.col:
	ld	a,(ed_cc)		; (past a full line: the next line's start)
	cp	BOX_INNER
	jr	c,.view
	xor	a
	ld	(ed_cc),a
	ld	hl,ed_cl
	inc	(hl)
.view:
	ld	a,(ed_top)		; the cursor's line in view
	ld	b,a
	ld	a,(ed_cl)
	cp	b
	jr	nc,.nu
	ld	(ed_top),a
	jr	.p2
.nu:
	sub	b
	cp	ED_ROWS
	jr	c,.p2
	ld	a,(ed_cl)
	sub	ED_ROWS-1
	ld	(ed_top),a
.p2:					; the rows, from line ed_top
	ld	hl,input
	ld	(ea_p),hl
	ld	a,(ed_len)
	ld	(ea_b),a
	xor	a
	ld	(ea_li),a
.p2l:
	ld	a,(ea_b)
	ld	b,a
	ld	hl,(ea_p)
	call	area_line
	ld	(ea_p),hl
	ld	a,b
	ld	(ea_b),a
	ld	a,c
	ld	(ea_n),a
	ld	a,(ed_top)
	ld	b,a
	ld	a,(ea_li)
	sub	b
	jr	c,.nx			; above the view
	cp	ED_ROWS
	ret	nc			; below it: done
	add	a,ED_TOP
	call	ea_row
.nx:
	ld	hl,ea_li
	inc	(hl)
	jr	.p2l

; ea_row: row A: "[" + the line (ea_n characters at ar_line) + "_" + "]",
; the cursor's cell reversed if it is line ed_cl.
ea_row:
	ld	b,a
	ld	c,0
	call	scr_at
	ld	a,A_FIELD
	ld	(scr_attr),a
	ld	a,'['
	call	scr_putc
	ld	hl,(ar_line)
	ld	e,0
.c:
	ld	a,e
	cp	BOX_INNER
	jr	nc,.end
	ld	a,(ea_li)		; the cursor?
	ld	b,a
	ld	a,(ed_cl)
	cp	b
	ld	a,A_FIELD
	jr	nz,.at
	ld	a,(ed_cc)
	cp	e
	ld	a,A_FIELD
	jr	nz,.at
	ld	a,A_SEL
.at:
	ld	(scr_attr),a
	ld	a,(ea_n)
	cp	e
	ld	a,'_'
	jr	z,.put
	jr	c,.put
	push	hl
	ld	d,0
	add	hl,de
	ld	a,(hl)
	pop	hl
.put:
	call	scr_putc
	inc	e
	jr	.c
.end:
	ld	a,A_FIELD
	ld	(scr_attr),a
	ld	a,']'
	jp	scr_putc

; ---- Words and the state -------------------------------------------------

s_noroom:	db	"No room to type: page too big",0
s_edkeys:	db	"ENTER keep  CAPS+1 cancel",0
s_formbig:	db	"Form too big to send",0
s_formaddr:	db	"Can't send to the form's address",0
s_on:		db	"on"
w_post:		db	"post",0
s_choose:	db	"Choose one",0
s_mnkeys:	db	"6/7 move ENTER pick CAPS+1 back",0
s_arkeys1:	db	"ENTER new line  CAPS+5/8 move",0
s_arkeys2:	db	"CAPS+1 done  CAPS+3 cancel",0

fu_id:		dw	0			; the field in use
fu_op:		db	0			; what form_hook does
fu_target:	dw	0
fu_form:	db	0
fu_full:	db	0			; the store ran out of room
fu_byte:	db	0
fu_meth:	db	0			; sending: 0 GET, 1 POST
fu_haspw:	db	0			;   the form has a password field
fu_first:	db	0			;   no pair written yet
fu_data:	dw	0			;   where the data starts,
fu_out:		dw	0			;   where it goes on,
fu_req:		dw	0			;   the request (header first),
fu_rlen:	dw	0			;   its length
fu_line:	dw	0			; a select's line
fu_nlen:	db	0
fu_name:	ds	NAME_KEEP
mn_n:		db	0			; the select menu: options,
mn_sel:		db	0			;   the chosen one,
mn_top:		db	0			;   the first shown,
mn_i:		db	0			;   counting
ed_drawer:	dw	0			; ed_line's drawing routine
ed_row:		db	0			; the editors
ed_col:		db	0
ed_w:		db	0
ed_len:		db	0
ed_cur:		db	0
ed_off:		db	0
ed_max:		db	0
ed_mask:	db	0
ed_attr:	db	0
ed_cattr:	db	0
ed_tmp:		db	0
ed_top:		db	0			; the area editor's first line shown
ed_cl:		db	0			;   the cursor's line, column
ed_cc:		db	0
ea_p:		dw	0
ea_b:		db	0
ea_n:		db	0
ea_pos:		db	0
ea_li:		db	0
ea_found:	db	0
