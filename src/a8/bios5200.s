; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; A BIOS for the Atari 5200, arqATR's own: the character set, the start, and the interrupt handlers games
; leave in place. Written from the hardware's documents, Atari's published equates (the names and preset
; vectors below are theirs, as cc65's atari5200.inc has them) and from what cartridges need of a BIOS; none
; of Atari's is in it. Games jump to the handlers by address, so those are fixed.
	.setcpu "6502"

; Page zero, which the vertical blank copies to the hardware and from it
POKMSK	= $00		; the IRQs that are on
RTCLOK	= $01		; a clock of frames, high byte first
CRITIC	= $03		; not 0: the vertical blank only counts
ATRACT	= $04		; from $80 up the colours change by themselves, to save the screen
SDLSTL	= $05
SDLSTH	= $06
SDMCTL	= $07
PCOLR0	= $08		; and the eight colours after it
PADDL0	= $11		; and the seven sticks after it
; For the start only, where the sticks go later
AT	= $11
ROW	= $13
DIGIT	= $14
BITS	= $15

VIMIRQ	= $0200
VVBLKI	= $0202
VVBLKD	= $0204
VDSLST	= $0206
VKYBDI	= $0208
VKYBDF	= $020A
VTRIGR	= $020C
VBRKOP	= $020E
VSERIN	= $0210
VSEROR	= $0212
VSEROC	= $0214
VTIMR1	= $0216
VTIMR2	= $0218
VTIMR4	= $021A

GTIA	= $C000
COLPM0	= GTIA + $12
COLPF0	= GTIA + $16
ANTIC	= $D400
DMACTL	= ANTIC
DLISTL	= ANTIC + 2
DLISTH	= ANTIC + 3
CHBASE	= ANTIC + 9
WSYNC	= ANTIC + $A
VCOUNT	= ANTIC + $B
NMIEN	= ANTIC + $E
NMIRES	= ANTIC + $F	; written; read, it is NMIST
POKEY	= $E800
POT0	= POKEY
KBCODE	= POKEY + 9
POTGO	= POKEY + $B
IRQEN	= POKEY + $E	; written; read, it is IRQST
SKCTL	= POKEY + $F

TITLE	= $BFE8		; the cartridge's name, 20 characters
YEAR	= $BFFC		; and the last two digits of its year; $FF in the second starts it at once
GOCART	= $BFFE

DLIST	= $2000
PICTURE	= $3000
LINES	= $3C80

	.segment "CODE"
	.org $F800
font:
	.include "font5200.s"

; --- IRQs

	.assert * = $FC00, error
irq:	jmp (VIMIRQ)

; The IRQ's own handler goes to a vector for each cause, with A pushed and X and Y as they were
.macro	take	bit, vector
	lda #<~(1 << bit)	; acknowledged, by turning it off and on
	sta IRQEN
	lda POKMSK
	sta IRQEN
	jmp (vector)
.endmacro

	.assert * = $FC03, error
sysirq:	pha
	lda IRQEN
	and #$20
	bne @more
	take 5, VSERIN
@more:	bit IRQEN
	bpl trigger
	bvc keypad
	jmp others

	.res $FC32 - *, $EA
	.assert * = $FC32, error
; None of POKEY's: a BRK, or nothing
break:	txa
	pha
	tsx
	lda $103, x
	and #$10
	beq @none
	jmp (VBRKOP)
@none:	pla
	tax
	pla
	rti

keypad:	take 6, VKYBDI

	.res $FC88 - *, $FF
trigger:
	lda #$7F
	sta IRQEN
	.assert * = $FC8D, error
	lda POKMSK
	sta IRQEN
	jmp (VTRIGR)

; --- NMIs: 16 cycles to a display list interrupt's handler, 17 to a vertical blank's

nmi:	bit NMIRES
	sta NMIRES
	bmi @line
	bvc @none
	jmp (VVBLKI)
@line:	jmp (VDSLST)
@none:	rti

	.res $FCB2 - *, $FF
; The end of every handler that pushed A, X and Y
	.assert * = $FCB2, error
xitvbl:	pla
	tay
	pla
	tax
	pla
	rti

	.assert * = $FCB8, error
sysvbl:	pha
	txa
	pha
	tya
	pha
	inc RTCLOK + 1
	bne @clock
	inc ATRACT
	inc RTCLOK
@clock:	lda CRITIC
	bne xitvbl
	lda SDLSTH
	sta DLISTH
	lda SDLSTL
	sta DLISTL
	lda SDMCTL
	sta DMACTL
	ldx #8
	ldy ATRACT
	bpl @colour
	ldy #$80
	sty ATRACT
@colour:
	lda PCOLR0, x
	cpy #$80
	bcc @plain
	eor RTCLOK
	and #$F6
@plain:	sta COLPM0, x
	dex
	bpl @colour
	ldx #7
@stick:	lda POT0, x
	sta PADDL0, x
	dex
	bpl @stick
	sta POTGO
	jmp (VVBLKD)

; The keypad: its key in A (0 to 9, * 10, # 11, Start 12, Pause 13, Reset 14), with A, X and Y pushed
	.assert * = $FD02, error
syskbd:	txa
	pha
	tya
	pha
	lda KBCODE
	lsr a
	and #$0F
	tax
	lda keys, x
	jmp (VKYBDF)
keys:	.byte $FF, 11, 0, 10, 14, 9, 8, 7, 13, 6, 5, 4, 12, 3, 2, 1

; --- The start

start:	sei
	cld
	ldx #$FF
	txs
	lda YEAR + 1
	cmp #$FF
	bne clear
	jmp (GOCART)

; The chips and memory cleared, the vectors set. Some games copy these 53 bytes to RAM, put an RTS after
; them and their own numbers for the last page to clear and how many, and call that: so it stays here, in
; one piece that runs anywhere, with those two numbers at $FD53 and $FD5B. X is $FF.
;
; Others copy from $FD42 to $FE92, to show a title of their own: they look for the INX to know the BIOS,
; put their title's address at $FE66, NOPs over the year at $FE74 to $FE7F, and an RTS at $FE92. So that
; runs anywhere too, with those in place. They run it below $1000, so only RAM from there up is cleared.
	.assert * = $FD32, error
clear:	inx
	txa
@page:	sta POKEY, x
	sta GTIA, x
	sta ANTIC, x
	sta $00, x
	inx
	bne @page
	.assert * = $FD42, error
	ldx #11
@vector:
	lda vectors, x
	sta VIMIRQ, x
	dex
	bpl @vector
	ldy #>font
	lda #0
	nop
	ldx #$3F
	.assert * = $FD54, error
	stx AT + 1
	sty CHBASE
	tay
	ldx #$30
	.assert * = $FD5C, error
@ram:	sta (AT), y
	iny
	bne @ram
	dec AT + 1
	dex
	bne @ram
	nop
	.assert * = $FD67, error
	stx AT + 1

	; Both serial counters running, and keys as they come
	lda #2
	sta SKCTL
	bne title

list:	.byte $70, $70, $70, $4D, <PICTURE, >PICTURE, $8D
list_end:
	.byte 7, 7, $41, <DLIST, >DLIST
digits:	.byte $80, $80, $90, $A8	; from the last to the first
; COPYRIGHT 19, in ANTIC's order and the second colour
.macro	letters	string
	.repeat .strlen(string), i
	.byte .strat(string, i) - $20 | $40
	.endrepeat
.endmacro
words:	letters "  COPYRIGHT 19      "

	; The title: 80 lines of picture at $3000, then the cartridge's name and year. It stays in RAM when the
	; game starts, and at these addresses, as there are games that go on to draw with it.
title:	ldx #89
	lda #$0D
@list:	sta DLIST, x
	dex
	bpl @list
	ldx #6
@top:	lda list, x
	sta DLIST, x
	dex
	bpl @top
	ldx #4
@end:	lda list_end, x
	sta DLIST + 85, x
	dex
	bpl @end
	; 5200 in the character set's digits, each dot a byte wide and eight lines high
	lda #<(PICTURE + 8 * 40 + 4)
	sta AT
	lda #>(PICTURE + 8 * 40 + 4)
	sta AT + 1
@row:	ldy #0
	ldx #3
@digit:	stx DIGIT
	lda ROW			; (0 from the clearing)
	lsr a
	lsr a
	lsr a
	ora digits, x
	tax
	lda font, x
	sta BITS
	ldx #8
@dot:	asl BITS
	lda #0
	bcc @blank
	lda #$55
@blank:	sta (AT), y
	iny
	dex
	bne @dot
	ldx DIGIT
	dex
	bpl @digit
	lda AT
	clc
	adc #40
	sta AT
	bcc @next
	inc AT + 1
@next:	inc ROW
	lda ROW
	cmp #64
	bne @row

	lda #>DLIST
	sta SDLSTH
	lda #$0F
	sta PCOLR0 + 5
	lda #$1D
	sta PCOLR0
	lda #$22
	sta SDMCTL
	lda #$C0
	sta NMIEN
	bne @name
	.res $FE63 - *, $FF

@name:	ldx #19
	.assert * = $FE65, error
@line:	lda TITLE, x
	sta LINES, x
	lda words, x
	sta LINES + 20, x
	dex
	bpl @line
	.assert * = $FE74, error
	lda YEAR
	sta LINES + 20 + 14
	lda YEAR + 1
	sta LINES + 20 + 15
	.assert * = $FE80, error
	lda #256 - 121		; about two seconds: the clock ends at 255
	sta RTCLOK + 1
@wait:	ldx RTCLOK + 1
	inx
	bne @wait
	stx CRITIC
	dex
	lda #2
	.res $FE92 - *, $EA
	.assert * = $FE92, error
	jmp (GOCART)

	.assert * = $FE95, error
; Copied to VIMIRQ at the start, and by some games again
vectors:
	.word sysirq, sysvbl, xitvbl, osdli, syskbd, xitvbl

; The display list interrupt's own handler: colour 0 falls by 2 each line down to the picture's end,
; from a start that moves with each frame
	.assert * = $FEA1, error
osdli:	pha
	txa
	pha
	tya
	pha
	ldx PCOLR0
	nop
	nop
	nop
	nop
	nop
	nop
	nop
	nop
@line:	stx WSYNC
	.assert * = $FEB3, error
	stx COLPF0
	dex
	dex
	lda VCOUNT
	cmp #109
	bne @line
	inc PCOLR0
	jmp xitvbl

; The rest of the causes, the order the handler looks for them in: serial output, its end (which
; shows when idle too, so only if it is on), then the timers
others:	lda IRQEN
	and #$10
	beq @output
	lda IRQEN
	and #8
	bne @timers
	lda POKMSK
	and #8
	bne @done
@timers:
	lda IRQEN
	nop
	nop
	nop
	lsr a
	bcc @one
	lsr a
	bcc @two
	lsr a
	bcc @four
	jmp break
@output:
	take 4, VSEROR
@done:	take 3, VSEROC
@one:	take 0, VTIMR1
@two:	take 1, VTIMR2
@four:	take 2, VTIMR4

	.res $FFFA - *, $FF
	.word nmi, start, irq
