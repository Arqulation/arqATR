; Copyright (c) 2026 Magnominus
;
; SPDX-License-Identifier: GPL-2.0-or-later
;
; arqATR's High Score Cart: a ROM at $3000-$3FFF that keeps games' best scores in the cart's 2K of
; battery-backed RAM at $1000, in the layout Atari's cart uses, so games (and save files) work with
; either. Written from what the cart does as seen from outside; see docs/DESIGN.md.
;
; Built with tools/asm6502.py into hsc.inc.

; --- The console
INPT4 = $0C
INPT5 = $0D
AUDV0 = $19
AUDV1 = $1A
BACKGRND = $20
P0C2 = $22
P1C2 = $26
P2C2 = $2A
P3C2 = $2E
MSTAT = $28
DPPH = $2C
DPPL = $30
CHARBASE = $34
CTRL = $3C
CTRL_ON = $4B           ; display on, 320A, black border; games' interrupts set this and FONT
SWCHA = $280
SWCHB = $282

; --- The cart's RAM
SAVED = $1000           ; the game's two zero page bytes while a call has them
SIGNATURE = $1002       ; 68 83 AA 55 9C once formatted
OWNER = $1008           ; up to 32 characters, how many at OWNER + 32
IDHI = $1029            ; the directory: 69 slots of game ID, level and age
IDLO = $106E
LEVEL = $10B3           ; $7F: a free slot
AGE = $10F8             ; 1 for the slot used last, 2 before it...
TABLES = $113D          ; slot n's five records at TABLES + 25n
SPARE = $17FA           ; the record pushed off the end of a table
SLOTS = 69
FREE = $7F

; --- The argument block, at the page in Y
B_ID = 0
B_LEVEL = 2             ; difficulty * 4 + player
B_NAME = 4              ; status leaves the game's number of levels and whether it found one here
B_DIFF = 6
B_SCORE = 8
B_DLL = 10
B_SOUND = 12
B_WAIT = 14
B_TOP = 15              ; status: the best score, BCD
B_SELF = $3A            ; the block's address
; The rest of its page from $50 and the page after are the game's loan to the cart while it shows
; a screen: row text, the game's zero page, then the display lists
B_ROWS = $50            ; five rows of 16 characters
B_ZP = $C0              ; $80-$9F kept here
L_DLL = $00             ; in the second page
L_DL = $B0
L_EMPTY = $FE

ROW = 16
B_MSG = $A0             ; the message, up to 24 characters

; --- Characters
FONT = $3900            ; seven rows, the top one on page $3F
BLANK = 26              ; an initial not picked
SPACE = 29
END = 31                ; picked to leave the rest of the initials blank
BACK = 32               ; picked to step back a character of the owner's name
DIGIT = 33

; --- Zero page: $94-$95 on every call; $80-$9F (kept) while a screen is up
BLOCK = $94
TAB = $80               ; the slot's table
NEXT = $82              ; the second page
SLOT = $84
PLACE = $85             ; the new score's row, $FF none
FRAMES = $86            ; two bytes: frames left to show the table
BIN = $88               ; three bytes: a score, binary
BCD = $8B               ; four bytes, most significant first
PREV = $8F              ; the joystick and button last frame
HELD = $90              ; frames a direction has been held
CURSOR = $91            ; the initial being picked, 3 when done
BLINK = $92
PLAYER = $93
OUT = $96               ; two bytes: where the display list is being written
TMP = $98
COUNT = $99
RESULT = $9A
LINES = $9B
WIDE = $9C              ; three bytes
MSGLEN = $9F

	.org $3000

; --- Calls

; Each call starts here: the game's $94-$95 kept in the cart, the block's address in them
prologue:
	cld
	lda BLOCK
	sta SAVED
	lda BLOCK+1
	sta SAVED+1
	lda #0
	sta BLOCK
	sty BLOCK+1
	ldy #B_SELF
	sta (BLOCK),y
	iny
	lda BLOCK+1
	sta (BLOCK),y
	jmp format

; The game's $94-$95 back; X and Y come back as Atari's cart leaves them, A as the call's result
epilogue:
	pha
	lda SAVED
	sta BLOCK
	lda SAVED+1
	sta BLOCK+1
	ldx #$FF
	ldy #$50
	pla
	rts

; Show: the game's table at its level, for the time the block asks or until fire
show:
	jsr prologue
	jsr find
	txa
	bpl @found
	lda #$FF
	jmp epilogue
@found:	ldy #B_ZP
	jsr saveZp
	jsr screenOpen
	stx SLOT
	lda #$FF
	sta PLACE
	jsr touch
	jsr tablePointer
	jsr screenBuild
	jsr waitShown
	lda #0
	jmp screenClose

; Enter: a score for the table, with the player's initials when it gets a place
enter:
	jsr prologue
	jsr quiet
	jsr find
	txa
	bpl @have
	jsr newSlot
@have:	ldy #B_ZP
	jsr saveZp
	jsr screenOpen
	stx SLOT
	jsr touch
	jsr tablePointer
	jsr readScore
	jsr placeScore
	lda #0
	sta RESULT
	jsr screenBuild
	lda PLACE
	bmi @wait
	lda #1
	sta RESULT
	jsr initials
@wait:	jsr waitShown
	lda RESULT
	jmp screenClose

	.include "hsc-status.s"
	.include "hsc-table.s"
	.include "hsc-screen.s"
	.include "hsc-owner.s"

	.include "hsc-font.s"

	.org $3FEB
	jmp restore
; Where the core puts a JMP for a blank cart to ask for the owner's name
	.word ASK
	.org $3FF7
	jmp status
	jmp show
	jmp enter
	.assert * == $4000, "the entry points end the ROM"
