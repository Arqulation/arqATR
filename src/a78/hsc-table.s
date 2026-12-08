; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; The High Score Cart's directory and score tables.

; A blank cart gets the signature, an owner of spaces and an empty directory, then asks for the
; owner's name when the core makes ASK a JMP
format:
	ldx #4
@check:	lda SIGNATURE,x
	cmp signature,x
	bne @blank
	dex
	bpl @check
	rts
@blank:	ldx #0
	lda #$FF
@fill:	sta $1100,x
	sta $1200,x
	sta $1300,x
	sta $1400,x
	sta $1500,x
	sta $1600,x
	sta $1700,x
	cpx #2
	bcc @keep
	sta $1000,x
@keep:	inx
	bne @fill
	ldx #4
@sign:	lda signature,x
	sta SIGNATURE,x
	dex
	bpl @sign
	lda #0
	sta SIGNATURE+5
	ldx #8
	lda #SPACE
@owner:	sta OWNER,x
	dex
	bpl @owner
	lda #9
	sta OWNER+32
	ldx #SLOTS-1
	lda #FREE
@free:	sta LEVEL,x
	dex
	bpl @free
ASK:	rts
	.word personalize

signature:
	.byte $68, $83, $AA, $55, $9C

; X = the slot holding the game's ID at its level, $FF none; Y = the slots holding its ID
find:
	ldy #B_LEVEL
	lda (BLOCK),y
	and #$FC
	pha
	ldy #B_ID+1
	lda (BLOCK),y
	pha
	dey
	lda (BLOCK),y
	pha
	lda #0
	pha
	lda #$FF
	pha
	tsx                     ; $101,x found, $102 count, $103 ID high, $104 ID low, $105 level
	ldy #SLOTS-1
@slot:	lda LEVEL,y
	cmp #FREE
	beq @next
	lda IDHI,y
	cmp $103,x
	bne @next
	lda IDLO,y
	cmp $104,x
	bne @next
	inc $102,x
	lda LEVEL,y
	cmp $105,x
	bne @next
	tya
	sta $101,x
@next:	dey
	bpl @slot
	pla
	tax
	pla
	tay
	pla
	pla
	pla
	rts

; A slot for the game at its level in X: the free one highest up, or else the one used longest ago,
; with its table emptied
newSlot:
	ldx #SLOTS-1
@free:	lda LEVEL,x
	cmp #FREE
	beq @take
	dex
	bpl @free
	ldx #SLOTS-1
	ldy #SLOTS-1
	lda #0
@old:	cmp AGE,y
	bcs @newer
	tya
	tax
	lda AGE,x
@newer:	dey
	bpl @old
@take:	ldy #B_ID
	lda (BLOCK),y
	sta IDHI,x
	iny
	lda (BLOCK),y
	sta IDLO,x
	iny
	lda (BLOCK),y
	and #$FC
	sta LEVEL,x
	txa
	pha
	lda BLOCK
	pha
	lda BLOCK+1
	pha
	jsr tableOf
	sta BLOCK
	sty BLOCK+1
	ldy #0
@blank:	lda #$DA
	sta (BLOCK),y
	iny
	lda #$9A
	sta (BLOCK),y
	iny
	lda #0
	sta (BLOCK),y
	iny
	sta (BLOCK),y
	iny
	sta (BLOCK),y
	iny
	cpy #25
	bcc @blank
	pla
	sta BLOCK+1
	pla
	sta BLOCK
	pla
	tax
	rts

; Slot SLOT becomes the one used last
touch:
	ldx SLOT
	lda AGE,x
	sta TMP
	ldy #SLOTS-1
@slot:	lda LEVEL,y
	cmp #FREE
	beq @next
	lda AGE,y
	cmp TMP
	bcs @next
	tya
	tax
	inc AGE,x
@next:	dey
	bpl @slot
	ldx SLOT
	lda #1
	sta AGE,x
	rts

; Slot X's table: A low, Y high; X ends at 0
tableOf:
	lda #<TABLES
	ldy #>TABLES
	cpx #0
	beq @done
@add:	clc
	adc #25
	bcc @same
	iny
@same:	dex
	bne @add
@done:	rts

tablePointer:
	ldx SLOT
	jsr tableOf
	sta TAB
	sty TAB+1
	rts

; The game's score, 8 BCD digits, into BIN, binary
readScore:
	ldy #B_SCORE
	lda (BLOCK),y
	sta OUT
	iny
	lda (BLOCK),y
	sta OUT+1
	ldy #3
@copy:	lda (OUT),y
	sta BCD,y
	dey
	bpl @copy
	lda #0
	sta BIN
	sta BIN+1
	sta BIN+2
	tax
@digit:	jsr times10
	txa
	lsr a
	tay
	lda BCD,y
	bcs @low
	lsr a
	lsr a
	lsr a
	lsr a
@low:	and #$0F
	clc
	adc BIN
	sta BIN
	bcc @next
	inc BIN+1
	bne @next
	inc BIN+2
@next:	inx
	cpx #8
	bne @digit
	rts

times10:
	asl BIN
	rol BIN+1
	rol BIN+2
	lda BIN
	sta WIDE
	lda BIN+1
	sta WIDE+1
	lda BIN+2
	sta WIDE+2
	asl BIN
	rol BIN+1
	rol BIN+2
	asl BIN
	rol BIN+1
	rol BIN+2
	clc
	lda BIN
	adc WIDE
	sta BIN
	lda BIN+1
	adc WIDE+1
	sta BIN+1
	lda BIN+2
	adc WIDE+2
	sta BIN+2
	rts

; C set when BIN is at least the score of the record at Y
atLeast:
	iny
	iny
	iny
	iny
	lda BIN+2
	cmp (TAB),y
	bne @done
	dey
	lda BIN+1
	cmp (TAB),y
	bne @done
	dey
	lda BIN
	cmp (TAB),y
@done:	rts

; PLACE = the row BIN would take, going up from the bottom while it at least equals the score
; above; $FF when it is 0 or beats none
fitScore:
	lda #$FF
	sta PLACE
	lda BIN
	ora BIN+1
	ora BIN+2
	beq @done
	ldx #4
	lda #20
	sta TMP
@up:	ldy TMP
	jsr atLeast
	bcc @done
	stx PLACE
	lda TMP
	sbc #5                  ; C set
	sta TMP
	dex
	bpl @up
@done:	rts

; BIN into the table at its row, the records below moving down and the row keeping its initials. Any
; score but 0 copies the last record to SPARE first, whether or not it is pushed off.
placeScore:
	jsr fitScore
	lda BIN
	ora BIN+1
	ora BIN+2
	beq @none
	ldy #20
	ldx #0
@spare:	lda (TAB),y
	sta SPARE,x
	iny
	inx
	cpx #5
	bne @spare
	lda PLACE
	bmi @none
	asl a
	asl a
	adc PLACE
	sta TMP
	adc #5
	sta COUNT
	lda TAB
	sec
	sbc #5
	sta OUT
	lda TAB+1
	sbc #0
	sta OUT+1
	ldy #24
@move:	cpy COUNT
	bcc @put
	lda (OUT),y
	sta (TAB),y
	dey
	bne @move
@put:	ldy TMP
	iny
	iny
	lda BIN
	sta (TAB),y
	iny
	lda BIN+1
	sta (TAB),y
	iny
	lda BIN+2
	sta (TAB),y
@none:	rts
