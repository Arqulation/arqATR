; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; Status runs while the game's display, and so its interrupts, carry on: its handler expects its
; own zero page, so status keeps to $94-$95 and the stack.

; Status: whether the game has a table at its level, its best score, the row its score would take
; and how many levels it has
status:
	jsr prologue
	jsr find
	tya
	ldy #B_NAME
	sta (BLOCK),y
	ldy #B_TOP+3
	lda #0
@clear:	sta (BLOCK),y
	dey
	cpy #B_TOP
	bcs @clear
	lda #$FF
	ldy #B_NAME+1
	sta (BLOCK),y
	txa
	bmi @none
	jsr topScore
	jsr fitStatus
	lda #0
	pha
	beq @wait
@none:	lda #$FF
	pha
@wait:	jsr waitStatus
	pla
	jmp epilogue

; Slot X's best score into the block as BCD, by doubling it up a bit at a time in decimal mode;
; X kept
topScore:
	txa
	pha
	lda BLOCK
	pha
	lda BLOCK+1
	pha
	jsr tableOf
	sta BLOCK
	sty BLOCK+1
	ldy #4
@get:	lda (BLOCK),y
	pha
	dey
	cpy #2
	bcs @get
	lda #24
	pha
	tsx                     ; $101,x bits left, $102-$104 the score, $105 block high, $106 low
	lda $105,x
	sta BLOCK+1
	lda $106,x
	sta BLOCK
	sed
@bit:	asl $102,x
	rol $103,x
	rol $104,x
	ldy #B_TOP+3
	lda (BLOCK),y
	adc (BLOCK),y
	sta (BLOCK),y
	dey
	lda (BLOCK),y
	adc (BLOCK),y
	sta (BLOCK),y
	dey
	lda (BLOCK),y
	adc (BLOCK),y
	sta (BLOCK),y
	dey
	lda (BLOCK),y
	adc (BLOCK),y
	sta (BLOCK),y
	dec $101,x
	bne @bit
	cld
	txa
	clc
	adc #6
	tax
	txs
	pla
	tax
	rts

; The row the game's score would take in slot X's table, as fitScore finds it, into the block
fitStatus:
	txa
	pha                     ; $10E,x the slot
	lda BLOCK
	pha                     ; $10D
	lda BLOCK+1
	pha                     ; $10C
	ldy #B_SCORE
	lda (BLOCK),y
	pha
	iny
	lda (BLOCK),y
	sta BLOCK+1
	pla
	sta BLOCK
	ldy #0
@bcd:	lda (BLOCK),y
	pha                     ; $10B-$108 the score, BCD, most significant first
	iny
	cpy #4
	bne @bcd
	lda #0
	ldy #6
@zero:	pha                     ; $107-$105 it in binary, high first; $104-$102 a copy
	dey
	bne @zero
	lda #8
	pha                     ; $101 digits left
	tsx
	lda $10C,x
	sta BLOCK+1
	lda $10D,x
	sta BLOCK

@digit:	asl $105,x              ; times 10: twice, kept, twice more, plus what was kept
	rol $106,x
	rol $107,x
	lda $105,x
	sta $102,x
	lda $106,x
	sta $103,x
	lda $107,x
	sta $104,x
	asl $105,x
	rol $106,x
	rol $107,x
	asl $105,x
	rol $106,x
	rol $107,x
	clc
	lda $105,x
	adc $102,x
	sta $105,x
	lda $106,x
	adc $103,x
	sta $106,x
	lda $107,x
	adc $104,x
	sta $107,x
	lda #0                  ; plus the next digit, shifted out of the top of the BCD
	ldy #4
@nibble:
	asl $108,x
	rol $109,x
	rol $10A,x
	rol $10B,x
	rol a
	dey
	bne @nibble
	clc
	adc $105,x
	sta $105,x
	bcc @next
	inc $106,x
	bne @next
	inc $107,x
@next:	dec $101,x
	bne @digit

	lda #$FF
	sta $102,x              ; the row
	lda #4
	sta $103,x              ; the record being tried
	lda $105,x
	ora $106,x
	ora $107,x
	beq @done
	lda $10E,x
	tax
	jsr tableOf
	sta BLOCK
	sty BLOCK+1
	tsx
@up:	lda $103,x
	asl a
	asl a
	adc $103,x
	adc #4
	tay
	lda $107,x
	cmp (BLOCK),y
	bne @compared
	dey
	lda $106,x
	cmp (BLOCK),y
	bne @compared
	dey
	lda $105,x
	cmp (BLOCK),y
@compared:
	bcc @done
	lda $103,x
	sta $102,x
	dec $103,x
	bpl @up
@done:	lda $10C,x
	sta BLOCK+1
	lda $10D,x
	sta BLOCK
	lda $102,x
	ldy #B_NAME+1
	sta (BLOCK),y
	ldy $10E,x
	txa
	clc
	adc #14
	tax
	txs
	tya
	tax
	rts

; The block's seconds, the game's sound running, counted on the stack
waitStatus:
	ldy #B_WAIT
	lda (BLOCK),y
	beq @done
@second:
	pha
	lda #60
@frame:	pha
	jsr frame
	pla
	sec
	sbc #1
	bne @frame
	pla
	sec
	sbc #1
	bne @second
@done:	rts
