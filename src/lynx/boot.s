; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; A boot ROM for the Atari Lynx, arqATR's own: it starts a cartridge as the console's does. Written from
; what the hardware's documents say, and from what cartridges need of a boot ROM; none of Atari's is in it.
;
; A cartridge opens with its loader in blocks of 51 bytes, each a number (lowest byte first) whose cube,
; modulo the key, is 50 bytes of loader and $15. A byte before them counts them, as 256 less their number.
; Each byte of the loader is stored as what it adds to the last. The loader goes to $0200 and is started
; there; it asks for the cartridge's next such part, at DEST, with a jump to $FE4A. A call to $FE00 picks a
; page of the cartridge, for the loader and for games. Those two addresses are all that cartridges use.
;
; boot.inc is this assembled, by cc65's assembler:
;   ca65 boot.s && ld65 -C boot.cfg boot.o -o boot.img && xxd -i < boot.img > boot.inc
	.setcpu "65SC02"

DEST	= $05		; and $06: where the next part goes (loaders set it)
COUNT	= $07		; blocks left, up to 0
SUM	= $08		; the loader's last byte
TIMES	= $09
SHIFT	= $0A
BITS	= $0B
SIZE	= 51
BLOCK	= $10		; the block as read
FACTOR	= BLOCK + SIZE
RESULT	= FACTOR + SIZE

SUZY	= $FC00
RCART0	= SUZY + $B2
MIKEY	= $FD00
SYSCTL1	= MIKEY + $87
IODAT	= MIKEY + $8B
MAPCTL	= $FFF9

; Loops over a number count X from -SIZE up to 0, so that the carry passes from byte to byte; the zero
; page wraps
FIRST	= 256 - SIZE
.define	AT(number)	<(number + SIZE), x

	.segment "CODE"
	.org $FE00

; Picks the cartridge's page A: its bits, highest first, into the cartridge's shift register. The
; strobe's high half puts the byte counter at 0.
page:	sec			; the bit that ends the loop
	rol a
@bit:	ldx #0
	bcc @put
	ldx #2
@put:	stx IODAT
	ldx #3
	stx SYSCTL1
	dex
	stx SYSCTL1
	bcc @turn		; the pin is left the other way up, as the console's own ROM leaves it
	ldx #0
@turn:	stx IODAT
	ldx #2
	asl a
	bne @bit
	rts

; No cartridge, or none that decrypts: a plain dark red screen
stop:	lda #$05
	sta MIKEY + $B0
@stay:	bra @stay
ignore:	rti

	.res $FE4A - *, $FF

; The next part of the loader, to DEST, then to $0200
	.assert * = $FE4A, error
part:	lda RCART0
	beq stop
	sta COUNT
	stz SUM
	lda #2
	sta IODAT
@block:	ldx #FIRST
@read:	lda RCART0
	sta AT(BLOCK)
	sta AT(RESULT)
	inx
	bne @read

; RESULT = BLOCK * BLOCK * BLOCK modulo the key: two multiplications, a bit at a time from the top.
; RESULT is kept under $36 in its top byte, a little over the key at most, which leaves room to double it
; and add BLOCK. The end needs no closer look: of the numbers it could be, one has $15 there.
	lda #2
	sta TIMES
@times:	ldx #FIRST
@move:	lda AT(RESULT)
	sta AT(FACTOR)
	stz AT(RESULT)
	inx
	bne @move
	ldy #SIZE - 1
@byte:	lda FACTOR, y
	sta SHIFT
	lda #8
	sta BITS
@bit:	ldx #FIRST
	clc
@twice:	rol AT(RESULT)
	inx
	bne @twice
	asl SHIFT
	bcc @under
	ldx #FIRST
	clc
@add:	lda AT(RESULT)
	adc AT(BLOCK)
	sta AT(RESULT)
	inx
	bne @add
@under:	lda RESULT + SIZE - 1
	cmp #$36
	bcc @next
	ldx #FIRST
@less:	lda AT(RESULT)
	sbc key - FIRST, x
	sta AT(RESULT)
	inx
	bne @less
	bra @under
@next:	dec BITS
	bne @bit
	dey
	bpl @byte
	dec TIMES
	bne @times

	lda RESULT + SIZE - 1
	cmp #$15
	beq @right
	jmp stop
@right:	iny			; 0
@store:	lda SUM
	clc
	adc RESULT, y
	sta SUM
	sta (DEST), y
	iny
	cpy #SIZE - 1
	bne @store
	tya
	clc
	adc DEST
	sta DEST
	bcc @more
	inc DEST + 1
@more:	inc COUNT
	beq @done
	jmp @block
@done:	clv
	ldy #2
	lda #0
	tax
	txs
	jmp $0200

start:	sei
	cld
	stz MAPCTL		; everything stays mapped; the write turns the memory's page mode on
	ldx #0
	txs
	; RAM up to the hardware's pages
	stz DEST
	stz DEST + 1
	ldy #DEST + 2
	txa
@clear:	sta (DEST), y
	iny
	bne @clear
	inc DEST + 1
	lda DEST + 1
	eor #>SUZY
	beq @hardware
	txa
	bra @clear
@hardware:
	ldx #set_end - set - 2
@set:	ldy set, x
	lda set + 1, x
	sta MIKEY, y
	dex
	dex
	bpl @set
	ldx #$1F
@black:	stz MIKEY + $A0, x
	dex
	bpl @black
	lda #>$0200
	sta DEST + 1
	lda #0
	jsr page
	jmp part

; Mikey's registers: 60 Hz lines and frames, the display on in colour at $2000, the cartridge's pins as
; outputs and its power on
set:	.byte $00, 158, $01, $18, $08, 104, $09, $1F
	.byte $87, $02, $8A, $03, $92, $0D, $94, $00, $95, $20
set_end:

; The key that cartridges are made for, lowest byte first: what the cubes are taken modulo. Worked out from
; cartridges: a block's cube less the loader it stands for is always a multiple of it.
key:
	.byte $79, $7E, $AC, $FD, $E1, $FE, $F4, $58, $2A, $BA, $F2, $4C, $36, $89, $64, $13, $1C
	.byte $D4, $1B, $38, $63, $4D, $3C, $6E, $30, $5A, $36, $00, $26, $B0, $A3, $B6, $19, $4A
	.byte $1C, $56, $FD, $3C, $B2, $71, $D7, $95, $26, $A2, $D8, $06, $28, $94, $A3, $B5, $35

	.res $FFFA - *, $FF
	.word ignore, start, ignore
