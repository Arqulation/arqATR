/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_A78_H
#define ARQ_ATR_A78_H

#include "a78/ym2151.h"
#include "atr.h"
#include "common/blip.h"
#include "common/pokey.h"
#include "common/riot.h"
#include "common/savekey.h"
#include "common/tiasound.h"
#include "cpu/m6502.h"

// AtrPort.buttons for a ProLine joystick: FIRE_1 is its left button, FIRE_2 its right
enum { A78_UP = 1, A78_DOWN = 2, A78_LEFT = 4, A78_RIGHT = 8, A78_FIRE_1 = 16, A78_FIRE_2 = 32 };
// AtrInput.console
enum { A78_RESET = 1, A78_SELECT = 2, A78_PAUSE = 4, A78_LEFT_A = 8, A78_RIGHT_A = 16 };

enum { A78_WIDTH = 320, A78_FIRST_LINE = 16, A78_MAX_HEIGHT = 292, A78_UNMAPPED = 0xFFFFFFFFu };

enum A78Kind { A78_FLAT, A78_SUPERGAME, A78_ABSOLUTE, A78_ACTIVISION, A78_SOUPER };

struct Maria {
	// Colour registers by palette and colour; entry 0 is the background
	uint8_t palette[32];
	uint16_t dpp, dll, dl, charbase;
	uint8_t offset, holey, readMode;
	bool nmi, dmaOn, colorKill, twoByteChars, kangaroo, writeMode, vblank;
	// The line being built and the one being shown: 160 cells of palette and colour
	uint8_t lineRam[2][160];
	uint8_t active;
	// How much of the line being shown is drawn: the rest waits for the palette it will have
	uint8_t shown;
};

struct A78Cart {
	const uint8_t* rom;
	uint32_t size;
	unsigned type;
	enum A78Kind kind;
	bool romAt4000, bank6At4000, mirrorRam;
	uint32_t ramSize;
	uint16_t pokeyAt;
	// The ROM offset at each 8K from $4000
	uint32_t map[6];
	uint8_t ram[0x8000];
	// A bare image of unknown board: RAM at $4000 shows the ROM under it until a byte is written
	bool ramGuess;
	uint8_t written[0x800];
	// SOUPER: its registers
	uint8_t souperBank, souperMode;
	uint32_t chrA, chrB, vBank, dBank;
};

struct A78 {
	struct M6502 cpu;
	struct Riot riot;
	struct TiaSound tia;
	struct Pokey pokey;
	struct Maria maria;
	struct A78Cart cart;
	// $1800-$27FF; pages zero and one are its second half's first two pages
	uint8_t ram[0x1000];
	uint8_t bus;
	int line, lineClock, cycleClocks, lines, height;
	uint8_t soundStep;
	bool dmaDone, wsync, frameDone, pal;
	// MARIA is reading (some boards answer MARIA differently)
	bool mariaFetch;
	int soundLevel;
	struct AtrInput input;
	// MARIA's clocks since power-on
	uint64_t time;
	// A SaveKey (or AtariVox) in the second port, for games whose header asks for one
	bool saveKey;
	struct SaveKey key;
	// A High Score Cart between the console and the game: its ROM at $3000 and its battery-backed
	// RAM at $1000, which keeps the scores
	bool hsc;
	uint8_t hscRam[0x800];
	// The XM expansion, for games whose header asks for it or for a YM2151: its control registers
	// ($470, $471, $472, $478 and $47C), a POKEY at $450 and the YM2151 at $460; its 128K of RAM
	// is kept apart, after the state
	bool xm, ymUsed;
	uint8_t xmCtrl1, xmCtrl2, xmCtrl3, xmCtrl4, xmCtrl5;
	struct Ym2151 ym;
	// The MARIA clock the YM2151 has run to, what is left over of a chip clock, and its output
	uint64_t ymTime;
	uint32_t ymRemainder;
	int ymLevel;
	// INPTCTRL, which the BIOS sets and then locks: bit 1 turns MARIA on, bit 2 swaps the cartridge
	// in for the BIOS. With the BIOS run, whether it turned the game away (taking it for a 2600 one)
	uint8_t inptctrl;
	bool inptLocked, biosRefused;
	uint32_t colors[256];
	struct Blip blip;
	uint8_t* rom;
	// Where each page reads from, or NULL where a read needs looking at (a78.c: pages)
	const uint8_t* page[256];
	// Not in save states: the recompiler (Balanced and Fast), the clock in MARIA's ticks as the CPU
	// has run it and as the machine has caught up with it
	struct Jit* jit;
	const uint8_t* jitMap;
	uint64_t ticks, done;
	bool jitOpen;
	uint8_t* xmRam;
	// The BIOS, when it is run: 4K (NTSC) or 16K (PAL) at the top of memory
	uint8_t* bios;
	uint32_t biosSize;
	// Not in save states either: the picture, which each frame draws again
	uint32_t pixels[A78_WIDTH * A78_MAX_HEIGHT];
	uint8_t hscRom[0x1000];
};

#endif
