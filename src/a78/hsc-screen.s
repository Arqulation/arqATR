; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; The High Score Cart's screen: the top of the game's own screen (or, if it has none, its name),
; then the difficulty name, a message, the owner and the five scores, in 320A text from the font
; at $3900.

; Text lines of the display, as display list addresses in the second page
DL_NAME = L_DL
DL_DIFF = L_DL + 7
DL_MSG = L_DL + 14
DL_OWNER = L_DL + 21
DL_ROW = L_DL + 28

; The game's $80-$9F into the block from Y, and back; X kept, and A on the way back
saveZp:
	txa
	pha
	ldx #0
@save:	lda $80,x
	sta (BLOCK),y
	iny
	inx
	cpx #32
	bne @save
	pla
	tax
	rts

loadZp:
	pha
	ldx #0
@load:	lda (BLOCK),y
	sta $80,x
	iny
	inx
	cpx #32
	bne @load
	pla
	rts

; The display off, so no more of the game's interrupts run, and the sound off
quiet:
	lda #$7F
	sta CTRL
	lda #0
	sta AUDV0
	sta AUDV1
	rts

; The second page and the player for a screen; X kept
screenOpen:
	jsr quiet
	txa
	pha
	ldx BLOCK+1
	inx
	stx NEXT+1
	lda #0
	sta NEXT
	ldy #B_LEVEL
	lda (BLOCK),y
	and #3
	sta PLAYER
	pla
	tax
	rts

screenClose:
	ldy #B_ZP
	jsr loadZp
	jmp epilogue

; The start of the next vertical blank
vblank:
@in:	bit MSTAT
	bmi @in
@out:	bit MSTAT
	bpl @out
	rts

; A frame, with the game's sound routine run once; no zero page, as status uses it too
frame:
	jsr vblank
	ldy #B_SOUND+1
	lda (BLOCK),y
	beq @quiet
	jsr @call
@quiet:	rts
@call:	dey
	lda (BLOCK),y
	tax
	iny
	lda (BLOCK),y
	cpx #0
	bne @same
	sec
	sbc #1
@same:	pha
	dex
	txa
	pha
	rts

; The player's stick and button: bit 0 up, 1 down, 2 left, 3 right, 4 fire
readInput:
	lda PLAYER
	and #1
	tax
	lda SWCHA
	cpx #0
	bne @second
	lsr a
	lsr a
	lsr a
	lsr a
@second:
	eor #$0F
	and #$0F
	sta TMP
	lda INPT4,x
	bmi @up
	lda TMP
	ora #$10
	sta TMP
@up:	lda TMP
	rts

; FRAMES = the block's seconds, in frames
seconds:
	ldy #B_WAIT
	lda (BLOCK),y
	sta FRAMES
	lda #0
	sta FRAMES+1
	asl FRAMES
	rol FRAMES+1
	asl FRAMES
	rol FRAMES+1
	lda FRAMES
	sta WIDE
	lda FRAMES+1
	sta WIDE+1
	ldx #4
@x16:	asl FRAMES
	rol FRAMES+1
	dex
	bne @x16
	lda FRAMES
	sec
	sbc WIDE
	sta FRAMES
	lda FRAMES+1
	sbc WIDE+1
	sta FRAMES+1
	rts

; Shows the table for the block's seconds, or until fire
waitShown:
	jsr seconds
@frame:	jsr frame
	lda FRAMES
	ora FRAMES+1
	beq @done
	jsr readInput
	and #$10
	bne @done
	lda FRAMES
	bne @low
	dec FRAMES+1
@low:	dec FRAMES
	jmp @frame
@done:	rts

; Puts up the screen for the table at TAB, PLACE's row picked out
screenBuild:
	jsr rowsText
	jsr message
	lda #$FF
	sta SWCHB
	jsr colours

	; The game's display list list from the top until 65 lines are in; a display list interrupt
	; on the game's first line gets one on the cart's first, for the game to call restore from
	ldy #B_DLL
	jsr pointer
	lda NEXT
	sta OUT
	lda NEXT+1
	sta OUT+1
	ldy #0
	sty LINES
	lda WIDE+1
	bne @game
	ldx #NAMED
	jsr putZones
	jmp @mine
@game:	lda (WIDE),y
	sta (OUT),y
	tax
	iny
	lda (WIDE),y
	sta (OUT),y
	iny
	lda (WIDE),y
	sta (OUT),y
	iny
	txa
	and #$0F
	sec
	adc LINES
	sta LINES
	cmp #65
	bcs @mine
	cpy #3 * 32
	bcc @game
@pad:	lda #65
	sec
	sbc LINES
	cmp #17
	bcc @fill
	lda #16
@fill:	tax
	clc
	adc LINES
	sta LINES
	dex
	txa
	sta (OUT),y
	iny
	lda NEXT+1
	sta (OUT),y
	iny
	lda #L_EMPTY
	sta (OUT),y
	iny
	lda LINES
	cmp #65
	bcc @pad

@mine:	sty TMP
	ldy #0
	lda (OUT),y
	and #$80
	ldy TMP
	ora zones
	sta (OUT),y
	iny
	lda NEXT+1
	sta (OUT),y
	iny
	lda zones+1
	sta (OUT),y
	iny
	ldx #2
	jsr putZones

@lists:	ldy #L_EMPTY
	lda #0
	sta (NEXT),y
	iny
	sta (NEXT),y

	ldy #B_NAME
	jsr pointer
	lda #26
	sta COUNT
	ldx #0
	ldy #DL_NAME
	jsr textLine
	ldy #B_DIFF
	jsr pointer
	ldx #0
	ldy #DL_DIFF
	jsr textLine
	lda BLOCK+1
	sta WIDE+1
	lda #B_MSG
	sta WIDE
	lda MSGLEN
	sta COUNT
	ldx #1 << 5
	ldy #DL_MSG
	jsr textLine
	lda #<OWNER
	sta WIDE
	lda #>OWNER
	sta WIDE+1
	lda OWNER+32
	cmp #33
	bcc @owner
	lda #32
@owner:	sta COUNT
	ldx #0
	ldy #DL_OWNER
	jsr textLine
	lda #ROW
	sta COUNT
	lda #0
	sta HELD
@row:	lda HELD
	asl a
	asl a
	asl a
	asl a
	adc #B_ROWS
	sta WIDE
	lda BLOCK+1
	sta WIDE+1
	ldx #2 << 5
	lda HELD
	cmp PLACE
	bne @plain
	ldx #3 << 5
@plain:	lda HELD
	asl a
	asl a
	asl a
	sec
	sbc HELD
	clc
	adc #DL_ROW
	tay
	jsr textLine
	inc HELD
	lda HELD
	cmp #5
	bne @row

	jsr vblank
	lda NEXT+1
	sta DPPH
	lda NEXT
	sta DPPL
	lda #CTRL_ON
	sta CTRL
	rts

; The screen's registers. A game whose interrupts change them while the screen is up calls restore
; to put them back.
restore:
	lda #CTRL_ON
	sta CTRL
colours:
	lda #0
	sta BACKGRND
	ldx #3
@colour:
	ldy palette,x
	lda shades,x
	sta $0000,y
	dex
	bpl @colour
	lda #>FONT
	sta CHARBASE
	rts

; Display list list entries from zones at X onto OUT at Y, up to the $FF
putZones:
	lda zones,x
	cmp #$FF
	beq @done
	sta (OUT),y
	iny
	lda NEXT+1
	sta (OUT),y
	iny
	lda zones+1,x
	sta (OUT),y
	iny
	inx
	inx
	bne putZones
@done:	rts

; WIDE = the block's pointer at Y; 0 shows nothing
pointer:
	lda (BLOCK),y
	sta WIDE
	iny
	lda (BLOCK),y
	sta WIDE+1
	rts

; Display list at Y in the second page: COUNT characters at WIDE in palette X (times 32), centred.
; A null pointer or no characters leaves it empty.
textLine:
	lda WIDE
	ora WIDE+1
	beq @empty
	lda COUNT
	beq @empty
	lda WIDE
	sta (NEXT),y
	iny
	lda #$60
	sta (NEXT),y
	iny
	lda WIDE+1
	sta (NEXT),y
	iny
	stx TMP
	lda #32
	sec
	sbc COUNT
	and #31
	ora TMP
	sta (NEXT),y
	iny
	lda COUNT
	asl a
	sta TMP
	lda #80
	sec
	sbc TMP
	sta (NEXT),y
	iny
@empty:	lda #0
	sta (NEXT),y
	iny
	sta (NEXT),y
	rts

; The message into the block, its length into MSGLEN: the player's number once a score gets a place
message:
	ldx #0
	lda PLACE
	bmi @copy
	ldx #placed - best
@copy:	ldy #B_MSG
@char:	lda best,x
	cmp #$FF
	beq @end
	sta (BLOCK),y
	iny
	inx
	bne @char
@end:	lda PLACE
	bmi @length
	dey
	lda PLAYER
	clc
	adc #DIGIT + 1
	sta (BLOCK),y
	iny
@length:
	tya
	sec
	sbc #B_MSG
	sta MSGLEN
	rts

; The five rows as text: rank, score and initials
rowsText:
	lda #0
	sta COUNT
@row:	lda COUNT
	asl a
	asl a
	adc COUNT
	sta TMP                 ; the record
	lda COUNT
	asl a
	asl a
	asl a
	asl a
	adc #B_ROWS
	tay
	lda COUNT
	adc #DIGIT + 1
	sta (BLOCK),y
	iny
	lda #SPACE
	sta (BLOCK),y
	iny
	sta (BLOCK),y
	iny
	sty LINES
	ldy TMP
	iny
	iny
	lda (TAB),y
	sta BIN
	iny
	lda (TAB),y
	sta BIN+1
	iny
	lda (TAB),y
	sta BIN+2
	jsr toBcd
	ldy LINES
	lda #0
	sta FRAMES              ; the digit
	sta FRAMES+1            ; 1 once one is shown
@digit:	lda FRAMES
	lsr a
	tax
	lda BCD,x
	bcs @right
	lsr a
	lsr a
	lsr a
	lsr a
@right:	and #$0F
	bne @show
	ldx FRAMES+1
	bne @show
	ldx FRAMES
	cpx #7
	beq @show
	lda #SPACE
	bne @put
@show:	ldx #1
	stx FRAMES+1
	clc
	adc #DIGIT
@put:	sta (BLOCK),y
	iny
	inc FRAMES
	lda FRAMES
	cmp #8
	bne @digit
	lda #SPACE
	sta (BLOCK),y
	iny
	sta (BLOCK),y
	iny
	sty LINES
	ldy TMP
	jsr unpack
	ldy LINES
	ldx #0
@initial:
	lda BCD,x
	sta (BLOCK),y
	iny
	inx
	cpx #3
	bne @initial
	inc COUNT
	lda COUNT
	cmp #5
	beq @done
	jmp @row
@done:	rts

; The player picks three letters for PLACE's row, starting from the ones it held: up and down to change
; one, fire to keep it, left to go back; the end mark leaves the rest blank
initials:
	lda PLACE
	asl a
	asl a
	adc PLACE
	tay
	jsr unpack
	lda #0
	sta CURSOR
	sta BLINK
	sta HELD
	jsr readInput
	sta PREV
@frame:	jsr showInitials
	jsr frame
	inc BLINK
	jsr readInput
	sta TMP
	and #$10
	beq @stick
	lda PREV
	and #$10
	bne @stick
	ldx CURSOR
	lda BCD,x
	cmp #END
	beq @end
	inx
	stx CURSOR
	cpx #3
	beq @done
	lda #0
	sta BLINK
	jmp @next
@stick:	lda TMP
	and #7
	beq @still
	lda PREV
	and #7
	sta COUNT
	lda TMP
	and #7
	cmp COUNT
	bne @move
	inc HELD
	lda HELD
	cmp #20
	bcc @next
	lda #12
	sta HELD
	bne @act
@still:	lda #0
	sta HELD
	beq @next
@move:	lda #0
	sta HELD
@act:	lda #0
	sta BLINK
	ldx CURSOR
	lda TMP
	lsr a
	bcc @down
	ldy BCD,x
	lda upFrom,y
	sta BCD,x
	jmp @next
@down:	lsr a
	bcc @left
	ldy BCD,x
	lda downFrom,y
	sta BCD,x
	jmp @next
@left:	lsr a
	bcc @next
	txa
	beq @next
	dec CURSOR
@next:	lda TMP
	sta PREV
	jmp @frame
@end:	lda #BLANK
@blank:	sta BCD,x
	inx
	cpx #3
	bne @blank
@done:	lda #$FF
	sta CURSOR
	jsr showInitials
	lda PLACE
	asl a
	asl a
	adc PLACE
	tay
	jsr pack
@release:
	jsr frame
	jsr readInput
	and #$10
	bne @release
	rts

; The initials into PLACE's row, the one being picked blinking
showInitials:
	lda PLACE
	asl a
	asl a
	asl a
	asl a
	adc #B_ROWS + ROW - 3
	tay
	ldx #0
@char:	lda BCD,x
	cpx CURSOR
	bne @put
	lda BLINK
	and #16
	beq @lit
	lda #SPACE
	bne @put
@lit:	lda BCD,x
@put:	sta (BLOCK),y
	iny
	inx
	cpx #3
	bne @char
	rts

; The rest goes in the room the font leaves on its pages
	.org FONT + 48

; Each line after the game's: lines less one, then its display list
zones:
	.byte $0F, L_EMPTY
	.byte $06, DL_DIFF
	.byte $08, L_EMPTY
	.byte $06, DL_MSG
	.byte $08, L_EMPTY
	.byte $06, DL_OWNER
	.byte $08, L_EMPTY
	.byte $06, DL_ROW, $04, L_EMPTY
	.byte $06, DL_ROW + 7, $04, L_EMPTY
	.byte $06, DL_ROW + 14, $04, L_EMPTY
	.byte $06, DL_ROW + 21, $04, L_EMPTY
	.byte $06, DL_ROW + 28, $04, L_EMPTY
	.byte $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY
	.byte $FF
; In place of the game's lines when it has none: its name, 65 lines in all
NAMED = * - zones
	.byte $09, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $06, DL_NAME, $0F, L_EMPTY
	.byte $FF
; The owner's name being asked for
OWNED = * - zones
	.byte $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY
	.byte $06, DL_DIFF, $0A, L_EMPTY, $06, DL_MSG, $0A, L_EMPTY, $06, DL_OWNER
	.byte $0F, L_EMPTY, $0D, L_EMPTY, $06, DL_ROW
	.byte $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY, $0F, L_EMPTY
	.byte $FF

palette:
	.byte P0C2, P1C2, P2C2, P3C2
shades:
	.byte $0E, $2A, $9C, $1E

	.charmap "ABCDEFGHIJKLMNOPQRSTUVWXYZ_.- '", 0
	.charmap "0123456789", DIGIT
best:	.text "BEST SCORES"
	.byte $FF
placed:	.text "GREAT SCORE PLAYER 1"
	.byte $FF

; The letter after and before each: blank, A-Z, '.', '-', the end mark, round again
upFrom:
	.byte 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16
	.byte 17, 18, 19, 20, 21, 22, 23, 24, 25, 27, 0, 28, 31, BLANK, BLANK, BLANK
downFrom:
	.byte BLANK, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14
	.byte 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, END, 25, 27, BLANK, BLANK, 28

	.org FONT + $130

; BIN, binary, into BCD, by doubling up a bit at a time in decimal mode
toBcd:
	lda #0
	sta BCD
	sta BCD+1
	sta BCD+2
	sta BCD+3
	ldx #24
	sed
@bit:	asl BIN
	rol BIN+1
	rol BIN+2
	lda BCD+3
	adc BCD+3
	sta BCD+3
	lda BCD+2
	adc BCD+2
	sta BCD+2
	lda BCD+1
	adc BCD+1
	sta BCD+1
	lda BCD
	adc BCD
	sta BCD
	dex
	bne @bit
	cld
	rts

; The initials of the record at Y into BCD..BCD+2. Two bytes hold three 5-bit letters: the first
; letter in the low bits of the first byte, the third in the low bits of the second, the middle one
; split over the top bits of both.
unpack:
	lda (TAB),y
	and #$1F
	sta BCD
	lda (TAB),y
	lsr a
	lsr a
	lsr a
	and #$1C
	sta BCD+1
	iny
	lda (TAB),y
	and #$3F
	sta BCD+2
	lda (TAB),y
	asl a
	rol a
	rol a
	and #3
	ora BCD+1
	sta BCD+1
	rts

; The initials into BCD..BCD+2 and the record at Y
pack:
	lda BCD+1
	lsr a
	lsr a
	asl a
	asl a
	asl a
	asl a
	asl a
	ora BCD
	sta (TAB),y
	iny
	lda BCD+1
	lsr a
	ror a
	ror a
	and #$C0
	ora BCD+2
	sta (TAB),y
	rts
