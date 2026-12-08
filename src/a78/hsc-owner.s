; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; The owner's name, asked for when a call finds the cart blank: up or right for the next character,
; down or left for the one before, fire to keep it. The end mark finishes the name and the arrow
; steps back one; a 32nd character finishes it too.

	.org FONT + $230

personalize:
	jsr ownerScreen
@frame:	jsr showName
	jsr frame
	inc BLINK
	jsr readInput
	sta TMP
	and #$10
	beq @stick
	lda PREV
	and #$10
	bne @stick
	lda CURSOR
	clc
	adc #B_ROWS
	tay
	lda (BLOCK),y
	cmp #END
	bne @step
	jmp @end
@step:	cmp #BACK
	bne @keep
	dec CURSOR
	bpl @shown
@keep:	iny
	sta (BLOCK),y
	inc CURSOR
	lda CURSOR
	cmp #32
	beq @done
@shown:	lda #0
	sta BLINK
	beq @next
@stick:	lda TMP
	and #$0F
	beq @still
	lda PREV
	and #$0F
	sta COUNT
	lda TMP
	and #$0F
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
	lda CURSOR
	clc
	adc #B_ROWS
	tay
	lda TMP
	and #$09
	beq @down
	lda (BLOCK),y
	cmp #END
	beq @arrow
	cmp #BACK
	beq @first
	adc #1
	bne @put
@arrow:	lda #BACK
	ldx CURSOR
	bne @put
@first:	lda #0
	beq @put
@down:	lda (BLOCK),y
	beq @wrap
	sec
	sbc #1
	bcs @put
@wrap:	lda #BACK
	ldx CURSOR
	bne @put
	lda #END
@put:	sta (BLOCK),y
@next:	lda TMP
	sta PREV
	jmp @frame

@end:	lda CURSOR
	bne @done
	lda #SPACE
	sta (BLOCK),y
	inc CURSOR
@done:	jsr ownerName
@release:
	jsr frame
	jsr readInput
	and #$10
	bne @release
	jsr quiet
	ldy #B_ZP
	jmp loadZp

	personalizeEnd = *
	.assert (FONT + $300 - personalizeEnd) >> 15 == 0, "personalize runs into the font"

	.org FONT + $330

; The name into the cart, with the end mark after it if it is short, and its length
ownerName:
	ldy #B_ROWS
	ldx #0
@copy:	lda (BLOCK),y
	sta OWNER,x
	iny
	inx
	cpx CURSOR
	bne @copy
	stx OWNER+32
	cpx #32
	beq @full
	lda #END
	sta OWNER,x
@full:	rts

; The name so far into its display list, the character being picked blinking
showName:
	lda CURSOR
	asl a
	sta COUNT
	lda #78
	sec
	sbc COUNT
	sta WIDE
	ldy #DL_ROW
	lda CURSOR
	beq @picked
	lda #B_ROWS
	sta (NEXT),y
	iny
	lda #$60
	sta (NEXT),y
	iny
	lda BLOCK+1
	sta (NEXT),y
	iny
	lda #32
	sec
	sbc CURSOR
	and #31
	ora #3 << 5
	sta (NEXT),y
	iny
	lda WIDE
	sta (NEXT),y
	iny
@picked:
	lda CURSOR
	clc
	adc #B_ROWS
	sta (NEXT),y
	iny
	lda #$60
	sta (NEXT),y
	iny
	lda BLOCK+1
	sta (NEXT),y
	iny
	ldx #31 | 3 << 5
	lda BLINK
	and #16
	beq @lit
	ldx #31 | 2 << 5
@lit:	txa
	sta (NEXT),y
	iny
	lda COUNT
	asl a
	clc
	adc WIDE
	sta (NEXT),y
	iny
	lda #0
	sta (NEXT),y
	iny
	sta (NEXT),y
	rts

	showNameEnd = *
	.assert (FONT + $400 - showNameEnd) >> 15 == 0, "the owner's name runs into the font"

	.org FONT + $430

; The screen asking for the name, the first character A
ownerScreen:
	ldy #B_ZP
	jsr saveZp
	jsr screenOpen
	lda #$FF
	sta SWCHB
	jsr colours
	lda NEXT
	sta OUT
	lda NEXT+1
	sta OUT+1
	ldy #L_DLL
	ldx #OWNED
	jsr putZones
	ldy #L_EMPTY
	lda #0
	sta (NEXT),y
	iny
	sta (NEXT),y
	sta LINES
@title:	ldx LINES
	lda titles,x
	sta WIDE
	lda titles+1,x
	sta WIDE+1
	lda titles+2,x
	sta COUNT
	ldy titles+3,x
	ldx #3 << 5
	jsr textLine
	lda LINES
	clc
	adc #4
	sta LINES
	cmp #12
	bne @title

	lda #0
	sta CURSOR
	sta BLINK
	sta HELD
	ldy #B_ROWS
	sta (BLOCK),y
	jsr showName
	jsr vblank
	lda NEXT+1
	sta DPPH
	lda NEXT
	sta DPPL
	lda #CTRL_ON
	sta CTRL
	jsr readInput
	sta PREV
	rts

titles:
	.word ask1
	.byte ask2 - ask1, DL_DIFF
	.word ask2
	.byte ask3 - ask2, DL_MSG
	.word ask3
	.byte ask4 - ask3, DL_OWNER
ask1:	.text "PERSONALIZE"
ask2:	.text "YOUR HIGH SCORE"
ask3:	.text "CARTRIDGE"
ask4:

	ownerScreenEnd = *
	.assert (FONT + $500 - ownerScreenEnd) >> 15 == 0, "the owner's screen runs into the font"
