/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a78.h"
#include "common/state.h"
#include "cpu/jit.h"
#include "crc32.h"

#include <ctype.h>
#include <stddef.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The Atari 7800: Sally (a 6502 that MARIA can halt), MARIA, a TIA for sound and the controllers'
// buttons, and a RIOT. Time is MARIA's 7.16 MHz clock: 454 clocks a line, a CPU cycle four of
// them (six when it talks to the TIA or RIOT). Each line MARIA walks a display list, halting the
// CPU while it does, and builds the line it will show one line later. The DMA costs and the
// order of each line's events follow A7800's model of the hardware.

enum { LINE_CLOCKS = 454, DMA_START = 28, DMA_LIMIT = 430 };

static void loadZone(struct A78* a);
static uint8_t peek(struct A78* a, uint16_t address);
static void pages(struct A78* a);

// --- Cartridge

// SOUPER: 32K of RAM at $4000 (part of it banked), a switched bank at $8000 and a fixed one at
// $C000, and for MARIA's fetches graphics windows anywhere in ROM. As Test7800 reads the board's
// Verilog.
static uint8_t souperRead(struct A78* a, uint16_t address) {
	struct A78Cart* c = &a->cart;
	uint32_t banks = c->size / 0x4000;
	if (address < 0x8000) {
		if (c->souperMode & 4) {
			if (address < 0x6000) {
				return c->ram[address - 0x4000];
			}
			return c->ram[(address < 0x7000 ? c->vBank : c->dBank) | (address & 0xFFF)];
		}
		return c->ram[address - 0x4000];
	}
	if (a->mariaFetch && (c->souperMode & 3) == 3) {
		if (address < 0xA000) {
			return c->rom[(banks - 1) * 0x4000 + (address - 0x8000)];
		}
		if (address < 0xC000) {
			uint32_t base = address & 0x80 ? c->chrB : c->chrA;
			return c->rom[(base | (address & 0x0F7F)) % c->size];
		}
		if (c->souperMode & 4) {
			if (address < 0xE000) {
				return c->ram[address - 0xC000];
			}
			return c->ram[(address < 0xF000 ? c->vBank : c->dBank) | (address & 0xFFF)];
		}
		return c->ram[address & 0x3FFF];
	}
	if (address < 0xC000) {
		return c->rom[c->souperBank * 0x4000 + (address - 0x8000)];
	}
	return c->rom[(banks - 1) * 0x4000 + (address - 0xC000)];
}

static void souperWrite(struct A78* a, uint16_t address, uint8_t value) {
	struct A78Cart* c = &a->cart;
	if (address < 0x8000) {
		if ((c->souperMode & 4) && address >= 0x6000) {
			c->ram[(address < 0x7000 ? c->vBank : c->dBank) | (address & 0xFFF)] = value;
		} else {
			c->ram[(address - 0x4000) & 0x3FFF] = value;
		}
		return;
	}
	if (address >= 0xC000) {
		return;
	}
	switch (address & 7) {
	case 0:
		c->souperBank = (value & 0x1F) % (c->size / 0x4000);
		break;
	case 1:
		c->chrA = (uint32_t) (value & 0xFE) << 11 | (uint32_t) (value & 1) << 7;
		break;
	case 2:
		c->chrB = (uint32_t) (value & 0xFE) << 11 | (uint32_t) (value & 1) << 7;
		break;
	case 3:
		c->souperMode = value & 7;
		break;
	case 4:
		c->vBank = (uint32_t) (value & 7) << 12;
		break;
	case 5:
		c->dBank = (uint32_t) (value & 7) << 12;
		break;
	}
}

// --- The XM expansion, as A7800 has it

// The YM2151 run up to a MARIA clock, its samples laid into the sound at their place in the frame
// (now is that clock's place); its clock is 3.58 MHz on NTSC and PAL machines alike
static void ymSyncTo(struct A78* a, uint64_t time, uint32_t now) {
	if (time <= a->ymTime) {
		return;
	}
	uint64_t elapsed = time - a->ymTime;
	a->ymTime = time;
	if (!a->ymUsed) {
		return;
	}
	const uint64_t num = 3579545, den = a->pal ? 7093788 : 7159090;
	uint64_t total = a->ymRemainder + elapsed * num;
	uint32_t clocks = (uint32_t) (total / den);
	a->ymRemainder = (uint32_t) (total % den);
	while (clocks) {
		int sample;
		if (ym2151Run(&a->ym, &clocks, &sample)) {
			uint32_t back = (uint32_t) ((clocks * den + a->ymRemainder) / num);
			uint32_t at = now > back ? now - back : 0;
			int level = sample / 2;
			if (level != a->ymLevel) {
				blipDelta2(&a->blip, at, level - a->ymLevel, level - a->ymLevel);
				a->ymLevel = level;
			}
		}
	}
}

static void ymSync(struct A78* a) {
	ymSyncTo(a, a->time, (uint32_t) (a->line * LINE_CLOCKS + a->lineClock));
}

// Where an XM RAM window at $4000 ($6000 for the second) reads from: the 8K page that Sally or
// MARIA picked, with A7800's high-page bit; -1 when the window is off
static int32_t xmAt(const struct A78* a, uint16_t address, bool maria) {
	if (a->xmCtrl5 & 1) {
		return address - 0x4000;
	}
	unsigned window = address >= 0x6000;
	if (address >= 0x8000 || !(a->xmCtrl1 & (0x20 << window))) {
		return -1;
	}
	unsigned page = ((maria ? a->xmCtrl3 : a->xmCtrl2) >> (window * 4)) & 15;
	return (int32_t) ((address & 0x1FFF) + page * 0x2000);
}

// A read the XM answers, or -1
static int xmRead(struct A78* a, uint16_t address) {
	if (address < 0x480) {
		if (address >= 0x450 && address < 0x460 && (a->xmCtrl1 & 0x10)) {
			return pokeyRead(&a->pokey, address);
		}
		if ((address == 0x460 || address == 0x461) && (a->xmCtrl1 & 0x80)) {
			ymSync(a);
			return ym2151Read(&a->ym, address & 1);
		}
		return 0xFF;
	}
	if (address < 0x4000) {
		return a->hsc && !(a->xmCtrl1 & 8) ? 0xFF : -1;
	}
	if (a->xmCtrl5 & 1) {
		return a->xmRam[address - 0x4000];
	}
	int32_t at = xmAt(a, address, a->mariaFetch);
	if (at < 0) {
		return -1;
	}
	unsigned window = address >= 0x6000;
	return a->xmRam[(uint32_t) at | ((a->xmCtrl1 >> window & 1u) << 8)];
}

static void pages(struct A78* a);

// Whether a write was the XM's
static bool xmWrite(struct A78* a, uint16_t address, uint8_t value) {
	if (address < 0x480) {
		if (address >= 0x450 && address < 0x460) {
			if (a->xmCtrl1 & 0x10) {
				pokeyWrite(&a->pokey, address, value);
			}
		} else if (address == 0x460 || address == 0x461) {
			if (a->xmCtrl1 & 0x80) {
				ymSync(a);
				a->ymUsed = true;
				ym2151Write(&a->ym, address & 1, value);
			}
		} else if (address >= 0x470) {
			switch (address) {
			case 0x470:
				a->xmCtrl1 = value;
				break;
			case 0x471:
				a->xmCtrl4 = value;
				break;
			case 0x472:
				a->xmCtrl5 = value;
				break;
			case 0x478:
				a->xmCtrl2 = value;
				break;
			case 0x47C:
				a->xmCtrl3 = value;
				break;
			}
			pages(a);
		}
		return true;
	}
	if (address < 0x4000) {
		return false;
	}
	if (a->xmCtrl5 & 2) {
		// The XM's write enable is off: nothing behind it sees the write either
		return true;
	}
	int32_t at = xmAt(a, address, false);
	if (at < 0) {
		return false;
	}
	a->xmRam[at] = value;
	return true;
}

static uint8_t cartRead(struct A78* a, uint16_t address) {
	struct A78Cart* c = &a->cart;
	if (a->xm) {
		int value = xmRead(a, address);
		if (value >= 0) {
			return (uint8_t) value;
		}
	}
	if (c->kind == A78_SOUPER && address >= 0x4000) {
		return souperRead(a, address);
	}
	if (c->pokeyAt && address >= c->pokeyAt && address < c->pokeyAt + 16) {
		return pokeyRead(&a->pokey, address);
	}
	if (address < 0x4000) {
		return a->bus;
	}
	if (c->ramSize && address < 0x8000 && !(c->pokeyAt == 0x4000 && address < 0x4010)) {
		if (c->ramSize == 0x4000 || address >= 0x6000 || c->mirrorRam) {
			uint16_t at = (address - 0x4000) & (c->ramSize - 1);
			if (!c->ramGuess || (c->written[at >> 3] >> (at & 7) & 1)) {
				return c->ram[at];
			}
		}
	}
	uint32_t bank = c->map[(address - 0x4000) >> 13];
	if (bank == A78_UNMAPPED) {
		return a->bus;
	}
	return c->rom[(bank + (address & 0x1FFF)) % c->size];
}

static void superGameBank(struct A78Cart* c, unsigned bank) {
	unsigned banks = c->size / 0x4000;
	if (c->romAt4000) {
		// The nine-bank board: bank 0 sits at $4000 and the switch reaches the other eight
		bank = bank % (banks - 1) + 1;
	} else {
		bank %= banks;
	}
	c->map[2] = bank * 0x4000;
	c->map[3] = bank * 0x4000 + 0x2000;
}

static void cartWrite(struct A78* a, uint16_t address, uint8_t value) {
	struct A78Cart* c = &a->cart;
	if (a->xm && xmWrite(a, address, value)) {
		return;
	}
	if (c->pokeyAt && address >= c->pokeyAt && address < c->pokeyAt + 16) {
		pokeyWrite(&a->pokey, address, value);
		return;
	}
	if (address < 0x4000) {
		return;
	}
	if (c->kind == A78_SOUPER) {
		souperWrite(a, address, value);
		return;
	}
	if (c->ramSize && address < 0x8000) {
		if (c->ramSize == 0x4000 || address >= 0x6000 || c->mirrorRam) {
			uint16_t at = (address - 0x4000) & (c->ramSize - 1);
			c->ram[at] = value;
			c->written[at >> 3] |= 1 << (at & 7);
			return;
		}
	}
	switch (c->kind) {
	case A78_SUPERGAME:
		if (address >= 0x8000 && address < 0xC000) {
			superGameBank(c, value);
			pages(a);
		}
		break;
	case A78_ABSOLUTE:
		if (address >= 0x8000 && address < 0xC000) {
			// 1 and 2 pick the first or second 16K for $4000
			unsigned bank = value & 2 ? 1 : 0;
			c->map[0] = bank * 0x4000;
			c->map[1] = bank * 0x4000 + 0x2000;
			pages(a);
		}
		break;
	case A78_ACTIVISION:
		if (address >= 0xFF80) {
			unsigned bank = address & 7;
			c->map[3] = bank * 0x4000;
			c->map[4] = bank * 0x4000 + 0x2000;
			pages(a);
		}
		break;
	default:
		break;
	}
}

static void cartReset(struct A78* a) {
	struct A78Cart* c = &a->cart;
	for (int i = 0; i < 6; i++) {
		c->map[i] = A78_UNMAPPED;
	}
	uint32_t size = c->size;
	switch (c->kind) {
	case A78_SUPERGAME: {
		unsigned banks = size / 0x4000;
		c->map[4] = (banks - 1) * 0x4000;
		c->map[5] = c->map[4] + 0x2000;
		if (c->romAt4000) {
			c->map[0] = 0;
			c->map[1] = 0x2000;
		} else if (!c->ramSize || c->ramGuess) {
			// With no RAM there, the bank before last shows at $4000
			c->map[0] = (banks - 2) * 0x4000;
			c->map[1] = c->map[0] + 0x2000;
		}
		superGameBank(c, 0);
		break;
	}
	case A78_ABSOLUTE:
		c->map[0] = 0;
		c->map[1] = 0x2000;
		for (int i = 2; i < 6; i++) {
			c->map[i] = size - 0x8000 + (i - 2) * 0x2000;
		}
		break;
	case A78_ACTIVISION:
		// Its 8K halves are wired crossed: the fixed parts come from the last two banks
		c->map[0] = 0x1A000;
		c->map[1] = 0x18000;
		c->map[2] = 0x1E000;
		c->map[3] = 0;
		c->map[4] = 0x2000;
		c->map[5] = 0x1C000;
		break;
	default:
		// A plain ROM sits at the top of memory
		for (int i = 0; i < 6; i++) {
			uint32_t address = 0x4000 + i * 0x2000;
			if (size <= 0xC000 && address >= 0x10000 - size) {
				c->map[i] = address - (0x10000 - size);
			} else if (size > 0xC000) {
				c->map[i] = size - 0xC000 + i * 0x2000;
			}
		}
		break;
	}
}

// --- Pages

// Plain RAM and ROM a read can take straight from; the rest goes through peek's checks
static const uint8_t* pageAt(struct A78* a, unsigned page) {
	struct A78Cart* c = &a->cart;
	if (page >= 0x18 && page < 0x28) {
		return a->ram + (page - 0x18) * 0x100;
	}
	if (page >= 0x28 && page < 0x30) {
		return a->ram + 0x800 + (page & 7) * 0x100;
	}
	if (a->hsc && page >= 0x10 && page < 0x18) {
		return a->hscRam + (page - 0x10) * 0x100;
	}
	if (a->hsc && page >= 0x30 && page < 0x40 && (!a->xm || (a->xmCtrl1 & 8))) {
		return a->hscRom + (page - 0x30) * 0x100;
	}
	unsigned biosPage = 0x100 - (a->biosSize >> 8);
	if (a->bios && !a->biosRefused && !(a->inptctrl & 4) && page >= biosPage) {
		return a->bios + (page - biosPage) * 0x100;
	}
	if (page < 0x40 || c->kind == A78_SOUPER || (c->pokeyAt >> 8) == page) {
		return NULL;
	}
	uint16_t address = page << 8;
	if (a->xm) {
		int32_t sally = xmAt(a, address, false), maria = xmAt(a, address, true);
		unsigned window = address >= 0x6000;
		if (sally >= 0) {
			// Straight from the page only when MARIA sees the same one and no high-page bit is set
			bool plain = (a->xmCtrl5 & 1) || (sally == maria && !(a->xmCtrl1 >> window & 1));
			return plain ? a->xmRam + sally : NULL;
		}
	}
	if (c->ramSize && address < 0x8000 && (c->ramSize == 0x4000 || address >= 0x6000 || c->mirrorRam)) {
		return c->ramGuess ? NULL : c->ram + ((address - 0x4000) & (c->ramSize - 1));
	}
	uint32_t bank = c->map[(address - 0x4000) >> 13];
	if (bank == A78_UNMAPPED || c->size % 0x100) {
		return NULL;
	}
	return c->rom + (bank + (address & 0x1FFF)) % c->size;
}

static void jitMapAt(struct A78* a, unsigned chunk);

static void pages(struct A78* a) {
	for (unsigned i = 0; i < 256; i++) {
		const uint8_t* page = pageAt(a, i);
		if (page == a->page[i]) {
			continue;
		}
		a->page[i] = page;
		if (a->jit && i >= 0x30) {
			for (unsigned k = 0; k < 0x100 >> JIT_CHUNK_SHIFT; k++) {
				jitMapAt(a, (i << 8 >> JIT_CHUNK_SHIFT) + k);
			}
		}
	}
}

// How many times a three-byte absolute instruction with one of these opcodes addresses the range
static int references(const uint8_t* rom, size_t size, const uint8_t* opcodes, int count, uint16_t from, uint16_t to) {
	int found = 0;
	for (size_t i = 0; i + 2 < size; i++) {
		uint16_t address = rom[i + 1] | rom[i + 2] << 8;
		if (address < from || address > to) {
			continue;
		}
		for (int k = 0; k < count; k++) {
			found += rom[i] == opcodes[k];
		}
	}
	return found;
}

static bool nameHas(const char* name, const char* word) {
	if (!name) {
		return false;
	}
	size_t n = strlen(word);
	for (const char* p = name; *p; p++) {
		size_t i = 0;
		while (i < n && p[i] && tolower((unsigned char) p[i]) == word[i]) {
			i++;
		}
		if (i == n) {
			return true;
		}
	}
	return false;
}

struct KnownGame {
	uint32_t crc;
	uint16_t type;
	uint8_t pal;
};

static const struct KnownGame* knownGame(uint32_t crc) {
	static const struct KnownGame games[] = {
#include "games.inc"
	};
	for (size_t i = 0; i < sizeof(games) / sizeof(games[0]); i++) {
		if (games[i].crc == crc) {
			return &games[i];
		}
	}
	return NULL;
}

static bool cartLoad(struct A78* a, const struct AtrGame* game, char* error, size_t errorSize) {
	struct A78Cart* c = &a->cart;
	const uint8_t* data = game->data;
	size_t size = game->size;
	bool headered = size > 128 && !memcmp(data + 1, "ATARI7800", 9);
	unsigned type = 0;
	a->pal = game->region == ATR_REGION_PAL;
	if (headered) {
		type = data[53] << 8 | data[54];
		// The save device: bit 1 (or the second controller type 10) a SaveKey or AtariVox
		a->saveKey = (data[58] & 2) || data[56] == 10;
		if (game->region == ATR_REGION_AUTO) {
			// Many headers leave the TV type at NTSC; a name that says PAL is believed over it
			a->pal = (data[57] & 1) || nameHas(game->name, "(pal") || nameHas(game->name, "(europe");
		}
		// The XM expansion when the header asks for it, or for a YM2151 (only the XM has one)
		a->xm = (data[0] >= 2 && (data[63] & 1)) || (type & 0x0800);
		data += 128;
		size -= 128;
		// Some old headers leave out the RAM at $4000, Winter Games' among them
		const struct KnownGame* listed = knownGame(arqCrc32(data, size));
		if (listed) {
			type |= listed->type & 0x0004;
		}
	} else if (game->region == ATR_REGION_AUTO) {
		a->pal = nameHas(game->name, "(europe") || nameHas(game->name, "(pal");
	}
	if (size < 0x1000) {
		snprintf(error, errorSize, "not a 7800 game: too small");
		return false;
	}
	a->rom = malloc(size);
	memcpy(a->rom, data, size);
	c->rom = a->rom;
	c->size = (uint32_t) size;
	if (!headered) {
		// A bare image: a known game's board comes from the table; otherwise it is told from the
		// size and from the addresses the code writes
		uint32_t crc = arqCrc32(data, size);
		const struct KnownGame* listed = knownGame(crc);
		bool known = listed;
		if (listed) {
			type = listed->type;
			if (game->region == ATR_REGION_AUTO) {
				a->pal = listed->pal;
			}
		}
		static const uint8_t stores[] = { 0x8D, 0x8E, 0x8C, 0x9D, 0x99 };
		static const uint8_t loads[] = { 0xAD, 0xBD, 0xB9 };
		int pokey4000 = references(data, size, stores, 5, 0x4000, 0x400F);
		int ram4000 = references(data, size, stores, 5, 0x4010, 0x7FFF);
		int pokey450 = references(data, size, stores, 5, 0x0450, 0x045F);
		int activision = references(data, size, stores, 5, 0xFF80, 0xFF87)
			+ references(data, size, loads, 3, 0xFF80, 0xFF87);
		if (!known && size > 0xC000) {
			if (size == 0x10000) {
				type = 0x0200;
			} else if (size == 0x20000 && activision >= 2) {
				type = 0x0100;
			} else {
				type = 0x0002;
				if (size % 0x20000) {
					type |= 0x0008;
				} else if (ram4000 >= 10) {
					// RAM, or the ROM bank under it: which one can't be told, so it is RAM that
					// shows the ROM until written
					type |= 0x0004;
					c->ramGuess = true;
				}
			}
		}
		if (!known && size >= 0x20000 && references(data, size, stores, 5, 0x8001, 0x8005) >= 10) {
			type = 0x10000;
		}
		if (!known) {
			if (pokey450 >= 10) {
				type |= 0x0040;
			} else if (pokey4000 >= 15 && !(type & 0x000C) && size != 0xC000) {
				type |= 0x0001;
			}
		}
	}
	c->kind = type & 0x10000 ? A78_SOUPER : type & 0x0200 ? A78_ABSOLUTE : type & 0x0100 ? A78_ACTIVISION : type & 0x0002 ? A78_SUPERGAME : A78_FLAT;
	c->romAt4000 = type & 0x0008;
	c->bank6At4000 = type & 0x0010;
	c->mirrorRam = type & 0x0080;
	if (type & 0x0004) {
		c->ramSize = 0x4000;
	} else if (type & 0x0080) {
		c->ramSize = 0x2000;
	}
	c->pokeyAt = type & 0x0040 ? 0x0450 : type & 0x0400 ? 0x0440 : type & 0x8000 ? 0x0800 : type & 0x0001 ? 0x4000 : 0;
	if (a->xm && !c->pokeyAt) {
		c->pokeyAt = 0x0450;
	}
	c->type = type;
	return true;
}

// --- MARIA

static inline bool holey(const struct Maria* m, uint16_t address) {
	return ((m->holey & 2) && (address & 0x9000) == 0x9000) || ((m->holey & 1) && (address & 0x8800) == 0x8800);
}

// A byte of graphics into the line being built: four cells of two bits, or two of four. A cell
// is its palette and colour; colour 0 leaves what is there unless Kangaroo mode is on.
static int cells(struct A78* a, uint16_t address, uint8_t x, uint8_t palette, bool wide) {
	struct Maria* m = &a->maria;
	uint8_t data = peek(a, address);
	if (!data && !m->kangaroo) {
		return wide ? 2 : 4;
	}
	uint8_t* line = m->lineRam[m->active];
	palette <<= 2;
	if (wide) {
		uint8_t c = (palette & 0x10) | (data & 0x0C) | data >> 6;
		if (((c & 3) || m->kangaroo) && x < 160) {
			line[x] = c;
		}
		x++;
		c = (palette & 0x10) | (data & 3) << 2 | (data & 0x30) >> 4;
		if (((c & 3) || m->kangaroo) && x < 160) {
			line[x] = c;
		}
		return 2;
	}
	for (int i = 0; i < 4; i++, x++) {
		uint8_t c = palette | (data >> (6 - 2 * i) & 3);
		if (((c & 3) || m->kangaroo) && x < 160) {
			line[x] = c;
		}
	}
	return 4;
}

// Walks the zone's display list for one line; gives the clocks the CPU is halted for
static int buildLine(struct A78* a) {
	struct Maria* m = &a->maria;
	memset(m->lineRam[m->active], 0, 160);
	if (!m->dmaOn) {
		return 0;
	}
	int cost = 16;
	uint16_t dl = m->dl;
	while ((peek(a, dl + 1) & 0x5F) && cost < DMA_LIMIT) {
		uint8_t mode = peek(a, dl + 1);
		uint16_t graphics = peek(a, dl + 2) << 8 | peek(a, dl);
		int width;
		uint8_t x, palette;
		bool indirect = false;
		if (!(mode & 0x1F)) {
			// The five-byte header: it also sets the write mode and may be indirect
			uint8_t second = peek(a, dl + 3);
			width = ((second ^ 0xFF) & 0x1F) + 1;
			palette = second >> 5;
			x = peek(a, dl + 4);
			m->writeMode = mode & 0x80;
			indirect = mode & 0x20;
			dl += 5;
			cost += 10;
		} else {
			width = ((mode ^ 0xFF) & 0x1F) + 1;
			palette = mode >> 5;
			x = peek(a, dl + 3);
			dl += 4;
			cost += 8;
		}
		bool holeKnown = false;
		for (int i = 0; i < width && cost < DMA_LIMIT; i++) {
			uint16_t from;
			if (indirect) {
				from = (m->charbase | peek(a, graphics + i)) + (m->offset << 8);
			} else {
				from = graphics + i + (m->offset << 8);
			}
			if (holey(m, from)) {
				// Holey DMA: nothing is fetched, at the cost of finding out once
				if (!holeKnown) {
					cost += 3;
				}
				holeKnown = true;
				continue;
			}
			if (indirect) {
				cost += 3;
				x += cells(a, from, x, palette, m->writeMode);
				if (m->twoByteChars) {
					x += cells(a, from + 1, x, palette, m->writeMode);
					cost += 6;
				} else {
					cost += 3;
				}
			} else {
				x += cells(a, from, x, palette, m->writeMode);
				cost += 3;
			}
		}
	}
	if (m->offset == 0) {
		// The zone's last line: the next zone's entry is read too, and its interrupt prepared
		cost += 8;
		if (peek(a, m->dll + 3) & 0x80) {
			cost += 17;
		}
	}
	return cost;
}

static void loadZone(struct A78* a) {
	struct Maria* m = &a->maria;
	uint8_t first = peek(a, m->dll);
	m->dl = peek(a, m->dll + 1) << 8 | peek(a, m->dll + 2);
	m->offset = first & 15;
	m->holey = first >> 5 & 3;
	m->nmi = first & 0x80;
}

// MARIA shows a line's 160 cells from 33.5 CPU cycles into it, one every half cycle, each in the
// colour its palette register has then: a palette changed partway along shows from there on
enum { SHOW_START = 134 };

// The line built last, shown up to cell end: the cells read as the read mode says
static void showLine(struct A78* a, int line, int end) {
	struct Maria* m = &a->maria;
	int y = line - A78_FIRST_LINE;
	int from = m->shown;
	if (end <= from) {
		return;
	}
	m->shown = (uint8_t) end;
	if (y < 0 || y >= a->height) {
		return;
	}
	uint32_t* out = a->pixels + (size_t) y * A78_WIDTH;
	const uint8_t* in = m->lineRam[!m->active];
	uint32_t colors[32];
	for (int i = 0; i < 32; i++) {
		uint8_t c = i & 3 ? m->palette[i] : m->palette[0];
		colors[i] = a->colors[m->colorKill ? c & 0x0F : c];
	}
	switch (m->readMode) {
	case 2:
		// 320B and 320D
		for (int x = from; x < end; x++) {
			uint8_t c = in[x];
			out[2 * x] = colors[(c & 0x10) | (c & 2) | (c >> 3 & 1)];
			out[2 * x + 1] = colors[(c & 0x10) | (c << 1 & 2) | (c >> 2 & 1)];
		}
		break;
	case 3:
		// 320A and 320C
		for (int x = from; x < end; x++) {
			uint8_t c = in[x];
			out[2 * x] = colors[(c & 0x1C) | (c & 2)];
			out[2 * x + 1] = colors[(c & 0x1C) | (c << 1 & 2)];
		}
		break;
	default:
		for (int x = from; x < end; x++) {
			out[2 * x] = out[2 * x + 1] = colors[in[x]];
		}
		break;
	}
}

static void sound(struct A78* a, uint32_t at) {
	int level = tiaSoundLevel(&a->tia) + a->pokey.level * 300;
	if (level != a->soundLevel) {
		blipDelta2(&a->blip, at, level - a->soundLevel, level - a->soundLevel);
		a->soundLevel = level;
	}
}

// The clock on this line of the next thing that happens
static inline int nextEvent(const struct A78* a) {
	if (!a->dmaDone) {
		return DMA_START;
	}
	if (a->soundStep < 2) {
		return a->soundStep ? 340 : 114;
	}
	return LINE_CLOCKS;
}

// Runs the machine through clocks of MARIA's time
static void advanceSlow(struct A78* a, int clocks) {
	struct Maria* m = &a->maria;
	while (clocks > 0) {
		int next = nextEvent(a);
		int step = next - a->lineClock < clocks ? next - a->lineClock : clocks;
		a->lineClock += step;
		a->done += (uint64_t) step;
		a->time += (uint64_t) step;
		clocks -= step;
		// The RIOT's timer and POKEY run on the CPU's clock, halted or not
		a->cycleClocks += step;
		int cycles = a->cycleClocks >> 2;
		a->cycleClocks &= 3;
		riotClocks(&a->riot, (uint32_t) cycles);
		if (a->cart.pokeyAt) {
			while (cycles > 0) {
				int quiet = pokeyQuietCycles(&a->pokey, cycles);
				if (quiet) {
					cycles -= quiet;
					continue;
				}
				int before = a->pokey.level;
				pokeyFullCycle(&a->pokey);
				if (a->pokey.level != before) {
					sound(a, a->line * LINE_CLOCKS + a->lineClock);
				}
				cycles--;
			}
		}
		if (a->lineClock < next) {
			break;
		}
		if (!a->dmaDone) {
			// DMA begins seven CPU cycles into the line
			a->dmaDone = true;
			m->active ^= 1;
			m->shown = 0;
			int line = a->line;
			a->mariaFetch = true;
			if (line == 16 && m->dmaOn) {
				m->dll = m->dpp;
				loadZone(a);
			}
			int stolen = 0;
			if (line > 15 && line < a->lines - 5) {
				stolen = buildLine(a);
			}
			if (line > 16 && line < a->lines - 5 && m->dmaOn) {
				if (m->offset == 0) {
					m->dll += 3;
					loadZone(a);
				} else {
					m->offset--;
				}
			}
			a->mariaFetch = false;
			if (m->nmi) {
				a->cpu.nmi = true;
				m->nmi = false;
			}
			if (a->wsync) {
				// The CPU is already held to the end of the line: the DMA's time is in that wait
			} else if (stolen >= DMA_LIMIT) {
				// Out of time: the CPU gets nothing until the next line
				clocks += LINE_CLOCKS - a->lineClock;
			} else {
				// The CPU's clock is MARIA's divided by four, so the halt ends on a cycle
				clocks += (stolen + 3) / 4 * 4;
			}
		} else if (a->lineClock >= LINE_CLOCKS) {
			showLine(a, a->line, 160);
			a->lineClock = 0;
			a->dmaDone = false;
			a->soundStep = 0;
			a->wsync = false;
			if (++a->line >= a->lines) {
				a->line = 0;
				a->frameDone = true;
			}
			if (a->line == 16) {
				m->vblank = false;
			} else if (a->line == a->lines - 5) {
				m->vblank = true;
			}
		} else {
			// The TIA's sound circuit is clocked twice a line
			a->soundStep++;
			tiaSoundPhase0(&a->tia);
			tiaSoundPhase1(&a->tia);
			sound(a, a->line * LINE_CLOCKS + a->lineClock);
		}
	}
}

static inline void advance(struct A78* a, int clocks) {
	if (a->lineClock + clocks < nextEvent(a)) {
		int cycles = (a->cycleClocks + clocks) >> 2;
		// A POKEY's output can't change in its quiet cycles
		bool pokey = a->cart.pokeyAt;
		if (!pokey || a->pokey.quiet >= cycles) {
			a->lineClock += clocks;
			a->done += (uint64_t) clocks;
			a->time += (uint64_t) clocks;
			a->cycleClocks = (a->cycleClocks + clocks) & 3;
			riotClocks(&a->riot, (uint32_t) cycles);
			if (pokey) {
				a->pokey.quiet -= (uint16_t) cycles;
				a->pokey.owedCycles += (uint16_t) cycles;
			}
			return;
		}
	}
	advanceSlow(a, clocks);
}

// --- The bus

static bool fire(const struct A78* a, int port, uint32_t button) {
	return a->input.port[port].buttons & button;
}

// A ProLine joystick's two buttons reach INPT0-3 while the RIOT holds the port's mode pin low;
// otherwise both pull the fire line, INPT4 or INPT5, low
static bool twoButton(const struct A78* a, int port) {
	uint8_t mask = port ? 0x10 : 0x04;
	return (a->riot.ddrB & mask) && !(a->riot.outB & mask);
}

static uint8_t tiaRead(struct A78* a, uint16_t address) {
	uint8_t value = 0;
	switch (address & 15) {
	case 8:
	case 9:
	case 10:
	case 11: {
		int port = ((address & 15) - 8) >> 1;
		bool right = !(address & 1);
		value = fire(a, port, right ? A78_FIRE_2 : A78_FIRE_1) ? 0x80 : 0;
		break;
	}
	case 12:
	case 13: {
		int port = (address & 15) - 12;
		bool down = !twoButton(a, port) && fire(a, port, A78_FIRE_1 | A78_FIRE_2);
		value = down ? 0 : 0x80;
		break;
	}
	}
	return value | (a->bus & 0x3F);
}

static uint8_t mariaRead(struct A78* a, uint16_t address) {
	if ((address & 0x1F) == 0x08) {
		return a->maria.vblank ? 0x80 : 0;
	}
	return a->bus;
}

static void mariaWrite(struct A78* a, uint16_t address, uint8_t value) {
	struct Maria* m = &a->maria;
	uint8_t reg = address & 0x1F;
	if ((reg & 3) || reg == 0x00 || reg == 0x1C) {
		// What is shown before this write keeps the old colours
		int cell = (a->lineClock - SHOW_START) / 2;
		if (a->dmaDone && cell > 0) {
			showLine(a, a->line, cell > 160 ? 160 : cell);
		}
	}
	if (reg & 3) {
		m->palette[reg] = value;
	}
	switch (reg) {
	case 0x00:
		m->palette[0] = value;
		break;
	case 0x04:
		a->wsync = true;
		break;
	case 0x0C:
		m->dpp = (m->dpp & 0x00FF) | value << 8;
		break;
	case 0x10:
		m->dpp = (m->dpp & 0xFF00) | value;
		break;
	case 0x14:
		m->charbase = value << 8;
		break;
	case 0x1C:
		m->colorKill = value & 0x80;
		if ((value >> 5 & 3) == 2) {
			m->dmaOn = true;
		} else if ((value >> 5 & 3) == 3) {
			m->dmaOn = false;
		}
		m->twoByteChars = value & 0x10;
		m->kangaroo = value & 0x04;
		m->readMode = value & 3;
		break;
	}
}

// What is at an address, without time passing: MARIA's own fetches use it too
static uint8_t peek(struct A78* a, uint16_t address) {
	const uint8_t* page = a->page[address >> 8];
	if (page) {
		return page[address & 0xFF];
	}
	if (address < 0x200 && (address & 0xC0)) {
		return a->ram[0x800 + address];
	}
	if (address >= 0x3000 || (a->cart.pokeyAt == 0x0800 && address >= 0x800 && address < 0x810)) {
		return cartRead(a, address);
	}
	if (address >= 0x1800) {
		if (address < 0x2800) {
			return a->ram[address - 0x1800];
		}
		return a->ram[0x800 + (address & 0x7FF)];
	}
	if (address < 0x400) {
		uint16_t low = address & 0xFF;
		if (low < 0x20) {
			return tiaRead(a, address);
		}
		if (low < 0x40) {
			return mariaRead(a, address);
		}
		if (address < 0x200) {
			// Pages zero and one are part of the second RAM chip
			return a->ram[0x800 + address];
		}
		if (low >= 0x80) {
			return riotRead(&a->riot, address);
		}
		return a->bus;
	}
	if (address < 0x480) {
		return cartRead(a, address);
	}
	if (address < 0x600) {
		return address & 0x80 ? a->riot.ram[address & 0x7F] : a->bus;
	}
	return a->bus;
}

static inline bool slow(uint16_t address) {
	// The TIA and RIOT are on the slow clock
	if (address >= 0x400) {
		return address >= 0x480 && address < 0x600 && (address & 0x80);
	}
	uint16_t low = address & 0xFF;
	return low < 0x20 || (address >= 0x200 && low >= 0x80);
}

static inline void cycle(struct A78* a, uint16_t address) {
	if (a->wsync) {
		// WSYNC holds the CPU to the end of the line
		advance(a, LINE_CLOCKS - a->lineClock);
	}
	advance(a, slow(address) ? 6 : 4);
}

#ifdef A78_IOLOG
static unsigned ioReads[0x400], ioWrites[0x400];
#endif

static inline uint8_t busRead(struct A78* a, uint16_t address) {
	cycle(a, address);
#ifdef A78_IOLOG
	if (address < 0x400) {
		ioReads[address]++;
	}
#endif
	a->bus = peek(a, address);
	return a->bus;
}

// The second port's clock (pin 4) and data (pin 3) lines after a write to SWCHA or SWACNT: an input
// pin floats high, and the chip can pull the data line low
static void saveKeyPort(struct A78* a) {
	uint8_t lines = a->riot.outA | ~a->riot.ddrA;
	saveKeyLines(&a->key, lines & 8, lines & 4, a->time);
	riotInputA(&a->riot, (uint8_t) ((a->riot.inA & 0xF0) | 0x0B | (saveKeyData(&a->key) ? 4 : 0)));
}

static inline void busWrite(struct A78* a, uint16_t address, uint8_t value) {
	cycle(a, address);
#ifdef A78_IOLOG
	if (address < 0x400) {
		ioWrites[address]++;
	}
#endif
	a->bus = value;
	if (address >= 0x3000 || (a->cart.pokeyAt == 0x0800 && address >= 0x800 && address < 0x810)) {
		cartWrite(a, address, value);
	} else if (address >= 0x1000 && address < 0x1800) {
		if (a->hsc) {
			a->hscRam[address - 0x1000] = value;
		}
	} else if (address >= 0x1800) {
		unsigned at = address < 0x2800 ? address - 0x1800u : 0x800u + (address & 0x7FF);
		a->ram[at] = value;
		if (a->jitMap && a->jitMap[0x1800 + at]) {
			jitWritten(a->jit, 0x1800 + at, 1);
		}
	} else if (address < 0x400) {
		uint16_t low = address & 0xFF;
		if (low < 0x20) {
			if (!a->inptLocked) {
				// INPTCTRL answers at every TIA address until it is locked. Locked with MARIA off,
				// the BIOS has taken the game for a 2600 one.
				a->inptctrl = value;
				a->inptLocked = value & 1;
				a->biosRefused = a->inptLocked && !(value & 2);
				pages(a);
			}
			struct TiaSound* t = &a->tia;
			switch (low) {
			case 0x15:
			case 0x16:
				t->channel[low - 0x15].audc = value & 15;
				break;
			case 0x17:
			case 0x18:
				t->channel[low - 0x17].audf = value & 31;
				break;
			case 0x19:
			case 0x1A:
				t->channel[low - 0x19].audv = value & 15;
				break;
			}
		} else if (low < 0x40) {
			mariaWrite(a, address, value);
		} else if (address < 0x200) {
			a->ram[0x800 + address] = value;
		} else if (low >= 0x80) {
			riotWrite(&a->riot, address, value);
			if (a->saveKey && !(address & 6)) {
				saveKeyPort(a);
			}
		}
	} else if (address < 0x480) {
		cartWrite(a, address, value);
	} else if (address < 0x600 && (address & 0x80)) {
		a->riot.ram[address & 0x7F] = value;
	}
}

#define M6502_BUS struct A78
#define M6502_RD(m, a) busRead(m, a)
#define M6502_WR(m, a, v) busWrite(m, a, v)
#define M6502_NAME(x) a78Cpu##x
#define M6502_CMOS 0
#include "cpu/m6502.inc"

static void jitSync(struct A78* a);

// One instruction on the interpreter, in Balanced and Fast
static void jitStep(struct A78* a) {
	jitSync(a);
	a78CpuStep(a, &a->cpu);
	a->ticks = a->done;
}

// MARIA's colours: 16 hues around the subcarrier's phase at 16 brightnesses
static void makeColors(struct A78* a) {
	const double pi = 3.14159265358979323846;
	for (int i = 0; i < 256; i++) {
		int hue = i >> 4, luma = i & 15;
		double y = luma / 15.0, r = y, g = y, b = y;
		if (hue) {
			double angle = (-44 + (hue - 1) * 25.7) * pi / 180;
			double in = 0.26 * cos(angle), q = 0.26 * sin(angle);
			y = 0.06 + y * 0.88;
			r = y + 0.956 * in + 0.621 * q;
			g = y - 0.272 * in - 0.647 * q;
			b = y - 1.106 * in + 1.703 * q;
		}
		double rgb[3] = { r, g, b };
		uint32_t pixel = 0;
		for (int c = 0; c < 3; c++) {
			double v = rgb[c] < 0 ? 0 : rgb[c] > 1 ? 1 : rgb[c];
			pixel = pixel << 8 | (uint32_t) (v * 255 + 0.5);
		}
		a->colors[i] = pixel;
	}
}

static void updateInput(struct A78* a) {
	uint8_t swcha = 0;
	for (int i = 0; i < 2; i++) {
		uint32_t b = a->input.port[i].buttons;
		uint8_t pins = 0x0F & ~((b & A78_UP ? 1 : 0) | (b & A78_DOWN ? 2 : 0) | (b & A78_LEFT ? 4 : 0)
			| (b & A78_RIGHT ? 8 : 0));
		if (i && a->saveKey) {
			pins = 0x0B | (saveKeyData(&a->key) ? 4 : 0);
		}
		swcha |= i ? pins : pins << 4;
	}
	riotInputA(&a->riot, swcha);
	uint32_t c = a->input.console;
	a->riot.inB = 0x34 | (c & A78_RESET ? 0 : 1) | (c & A78_SELECT ? 0 : 2) | (c & A78_PAUSE ? 0 : 8)
		| (c & A78_LEFT_A ? 0x40 : 0) | (c & A78_RIGHT_A ? 0x80 : 0);
}

static void power(struct A78* a) {
	memset(&a->cpu, 0, sizeof(a->cpu));
	memset(a->ram, 0, sizeof(a->ram));
	memset(&a->maria, 0, sizeof(a->maria));
	memset(a->cart.ram, 0, sizeof(a->cart.ram));
	memset(a->cart.written, 0, sizeof(a->cart.written));
	a->cart.souperBank = a->cart.souperMode = 0;
	a->cart.chrA = a->cart.chrB = a->cart.vBank = a->cart.dBank = 0;
	riotReset(&a->riot);
	tiaSoundReset(&a->tia);
	pokeyReset(&a->pokey);
	// The XM starts a game as its own boot code leaves it: everything off but the High Score Cart
	a->xmCtrl1 = 0x08;
	a->xmCtrl2 = a->xmCtrl3 = a->xmCtrl4 = a->xmCtrl5 = 0;
	if (a->xmRam) {
		memset(a->xmRam, 0, 0x20000);
	}
	ym2151Reset(&a->ym);
	a->ymUsed = false;
	a->ymTime = a->time;
	bool bios = a->bios && !a->biosRefused;
	a->inptctrl = bios ? 0 : 7;
	a->inptLocked = !bios;
	cartReset(a);
	pages(a);
	a->maria.vblank = true;
	// The BIOS hands over during the vertical blank, after the visible lines
	const char* at = getenv("A78_START_LINE");
	a->line = at ? atoi(at) : 0;
	a->lineClock = 0;
	a->dmaDone = false;
	a->wsync = false;
	a->cpu.s = 0xFD;
	a->cpu.p = FLAG_I | FLAG_U;
	// Without the BIOS the cartridge starts as the BIOS would leave it: straight in 7800 mode,
	// with the RIOT driving both joysticks' mode pins low (two-button mode), which some games
	// rely on rather than setting it up themselves
	if (!bios) {
		a->riot.ddrB = 0x14;
		a->riot.outB = 0x00;
	}
	a78CpuReset(a, &a->cpu);
}

// --- The recompiler's view of the 7800

// The machine caught up with the CPU's clock
static void jitSync(struct A78* a) {
	if (!a->cart.pokeyAt) {
		if (a->ticks > a->done) {
			advance(a, (int) (a->ticks - a->done));
		}
	} else while (a->ticks > a->done) {
		// A POKEY's output changes are timed at the end of the access they happen in: compiled code's
		// accesses are four ticks each, and its quiet cycles can go at once
		uint64_t left = a->ticks - a->done;
		uint64_t quiet = a->pokey.quiet > 1 ? (uint64_t) (a->pokey.quiet - 1) * 4 : 0;
		advance(a, (int) (left <= quiet ? left : quiet >= 4 ? quiet : 4));
	}
	a->ticks = a->done;
}

static uint8_t jitRead(void* console, uint16_t address) {
	struct A78* a = console;
	jitSync(a);
	uint8_t value = busRead(a, address);
	a->ticks = a->done;
	return value;
}

static void jitWrite(void* console, uint16_t address, uint8_t value) {
	struct A78* a = console;
	jitSync(a);
	busWrite(a, address, value);
	a->ticks = a->done;
}

static void jitStepAt(void* console) {
	jitStep(console);
}

// MARIA's DMA (which steals cycles, raises the NMI and reads what the CPU wrote) and the frame's end
// happen on the interpreter, as does a WSYNC's hold.
static uint64_t jitDue(void* console, bool* leave) {
	struct A78* a = console;
	jitSync(a);
	*leave = a->frameDone;
	if (a->wsync) {
		return a->ticks;
	}
	int until = a->dmaDone ? LINE_CLOCKS - a->lineClock + DMA_START : DMA_START - a->lineClock;
	if (a->dmaDone && a->line == a->lines - 1) {
		until = LINE_CLOCKS - a->lineClock;
	}
	return a->ticks + (uint64_t) until;
}

// Plain memory by 64-byte chunk: the RAM (code only where no other address reaches it but the
// mirror above, whose writes go through busWrite) and the cartridge's ROM
static void jitMapAt(struct A78* a, unsigned chunk) {
	unsigned address = chunk << JIT_CHUNK_SHIFT;
	uint8_t* ram = NULL;
	const uint8_t* read = NULL;
	bool code = false;
	if (address < 0x200 && (address & 0xC0)) {
		ram = a->ram + 0x800 + address;
	} else if (address >= 0x1800 && address < 0x2800) {
		ram = a->ram + (address - 0x1800);
		code = !((address & 0xFF00) == 0x2000 || (address & 0xFF00) == 0x2100) || !(address & 0xC0);
	} else if (address >= 0x2800 && address < 0x3000) {
		read = a->ram + 0x800 + (address & 0x7FF);
	} else if (a->hsc && address >= 0x1000 && address < 0x1800) {
		ram = a->hscRam + (address - 0x1000);
	} else if (a->hsc && address >= 0x3000 && address < 0x4000 && a->page[address >> 8]) {
		read = a->hscRom + (address - 0x3000);
		code = true;
	} else if (address >= 0x4000 && a->page[address >> 8]) {
		read = a->page[address >> 8] + (address & 0xFF);
		code = read >= a->cart.rom && read < a->cart.rom + a->cart.size;
	}
	jitMapChunk(a->jit, chunk, ram ? ram : read, ram, code);
}

static void jitMapAll(struct A78* a) {
	for (unsigned chunk = 0; chunk < JIT_CHUNKS; chunk++) {
		jitMapAt(a, chunk);
	}
}

static void jitStart(struct A78* a) {
	struct JitConsole io = {
		.console = a,
		.cpu = &a->cpu,
		.ticks = &a->ticks,
		.cmos = 0,
		.accessTicks = 4,
		.open = &a->jitOpen,
		.ioExtra = 2,
		.stepAtDeadline = true,
		.bus = &a->bus,
		.step = jitStepAt,
		.due = jitDue,
		.read = jitRead,
		.write = jitWrite,
	};
	a->ticks = a->done;
	a->jit = jitCreate(&io);
	if (a->jit) {
		jitMapAll(a);
		a->jitMap = jitCodeMap(a->jit);
	}
}

static void* create(const struct AtrGame* game, char* error, size_t errorSize) {
	struct A78* a = calloc(1, sizeof(*a));
	if (!a) {
		return NULL;
	}
	if (!cartLoad(a, game, error, errorSize)) {
		free(a);
		return NULL;
	}
	// A High Score Cart unless the game saves to a SaveKey or the player took it out: Atari's ROM when
	// the frontend gives it, arqATR's own otherwise
	const char* hsc = game->option ? game->option("a78_hsc") : NULL;
	if (!a->saveKey && !(hsc && !strcmp(hsc, "off"))) {
		static const uint8_t builtIn[] = {
#include "hsc.inc"
		};
		_Static_assert(sizeof(builtIn) == sizeof(a->hscRom), "hsc.inc is the cart's 4K");
		bool atari = game->bios2 && game->bios2Size == sizeof(a->hscRom);
		a->hsc = true;
		memcpy(a->hscRom, atari ? game->bios2 : builtIn, sizeof(a->hscRom));
		// hsc.s keeps at $3FEE where a JMP makes a blank cart ask for the owner's name
		if (!atari && !strcmp(hsc ? hsc : "", "builtin_owner")) {
			a->hscRom[(a->hscRom[0xFEE] | a->hscRom[0xFEF] << 8) - 0x3000] = 0x4C;
		}
	}
	if (a->xm && !(a->xmRam = calloc(1, 0x20000))) {
		free(a->rom);
		free(a);
		return NULL;
	}
	// The BIOS for the game's TV system, if it was given: it shows the Atari logo and, on NTSC
	// machines, checks the cartridge's signature before it starts the game
	if (game->bios && game->biosSize == (a->pal ? 0x4000u : 0x1000u) && (a->bios = malloc(game->biosSize))) {
		memcpy(a->bios, game->bios, game->biosSize);
		a->biosSize = (uint32_t) game->biosSize;
	}
	a->lines = a->pal ? 313 : 263;
	a->height = a->lines - 5 - A78_FIRST_LINE;
	blipInit(&a->blip, a->pal ? 7093788.0 : 7159090.0, ATR_SAMPLE_RATE);
	// The chip's 5 ms write, in MARIA's clocks
	saveKeyInit(&a->key, a->pal ? 35469 : 35795);
	makeColors(a);
	updateInput(a);
	power(a);
	return a;
}

static void destroy(void* console) {
	struct A78* a = console;
	if (getenv("ATR_DEBUG")) {
		fprintf(stderr, "dpp %04X dma %d rm %d cw %d kang %d charbase %04X bank %X\n", a->maria.dpp, a->maria.dmaOn,
			a->maria.readMode, a->maria.twoByteChars, a->maria.kangaroo, a->maria.charbase, a->cart.map[2]);
		fprintf(stderr, "type %04X kind %d pokey %04X ram %X, %s%s%s\n", a->cart.type, a->cart.kind, a->cart.pokeyAt,
			a->cart.ramSize, a->pal ? "PAL" : "NTSC", a->cpu.jammed ? ", CPU jammed" : "",
			!a->bios ? "" : a->biosRefused ? ", the BIOS refused the game" : ", through the BIOS");
		if (a->xm) {
			fprintf(stderr, "xm %02X %02X %02X %02X %02X, YM %s\n", a->xmCtrl1, a->xmCtrl4, a->xmCtrl5, a->xmCtrl2,
				a->xmCtrl3, a->ymUsed ? "used" : "unused");
		}
	}
#ifdef A78_IOLOG
	for (int i = 0; i < 0x400; i++) {
		if ((i & 0xFF) < 0x40 || i >= 0x280) {
			if (ioReads[i] || ioWrites[i]) {
				fprintf(stderr, "%03X r%u w%u\n", i, ioReads[i], ioWrites[i]);
			}
		}
	}
#endif
	jitDestroy(a->jit);
	free(a->bios);
	free(a->xmRam);
	free(a->rom);
	free(a);
}

static void reset(void* console, bool hard) {
	struct A78* a = console;
	if (hard) {
		power(a);
	}
}

static void run(void* console, const struct AtrInput* input) {
	struct A78* a = console;
	a->input = *input;
	updateInput(a);
	a->frameDone = false;
	if (atrMode == ATR_EXACT) {
		jitDestroy(a->jit);
		a->jit = NULL;
		a->jitMap = NULL;
	} else if (!a->jit) {
		jitStart(a);
	}
	static int trace = -1;
	if (trace < 0) {
		trace = getenv("ATR_TRACE") ? atoi(getenv("ATR_TRACE")) : 0;
	}
	while (!a->frameDone) {
		if (trace > 0) {
			trace--;
			fprintf(stderr, "%04X a%02X x%02X y%02X s%02X p%02X line %d c%d\n", a->cpu.pc, a->cpu.a, a->cpu.x, a->cpu.y,
				a->cpu.s, a->cpu.p, a->line, a->lineClock);
		}
		if (a->jit) {
			if (!trace && jitRun(a->jit)) {
				continue;
			}
			jitStep(a);
		} else {
			a78CpuStep(a, &a->cpu);
		}
	}
	if (a->biosRefused && !(a->inptctrl & 2)) {
		// The game starts again as it does without the BIOS
		power(a);
	}
	// The frame ended at line 0; the CPU may have run a few clocks past it
	uint32_t past = (uint32_t) (a->line * LINE_CLOCKS + a->lineClock);
	ymSyncTo(a, a->time - past, (uint32_t) a->lines * LINE_CLOCKS);
	blipEnd(&a->blip, (uint32_t) a->lines * LINE_CLOCKS);
}

static void video(void* console, struct AtrVideo* v) {
	struct A78* a = console;
	v->pixels = a->pixels;
	v->width = A78_WIDTH;
	v->height = a->height;
	v->pitch = A78_WIDTH;
	v->aspect = 4.0 / 3.0;
}

static int audio(void* console, int16_t* samples, int max) {
	struct A78* a = console;
	return blipRead(&a->blip, samples, max);
}

static double fps(void* console) {
	struct A78* a = console;
	return (a->pal ? 7093788.0 : 7159090.0) / LINE_CLOCKS / a->lines;
}

// The machine as it stands, up to what isn't saved
enum { STATE_WHOLE = offsetof(struct A78, jit), STATE_HOLES = 9 };

// What a state leaves out of that, in the order of the struct: memory and chips the game doesn't
// have, the colours (made from the region), the empty part of the sound's buffer and the page table (made
// from the banks)
static int stateHoles(const struct A78* a, struct StateHole holes[STATE_HOLES]) {
	const struct A78Cart* c = &a->cart;
	int count = 0;
	size_t const ram = c->kind == A78_SOUPER ? sizeof(c->ram) : c->ramSize;
	if (ram < sizeof(c->ram)) {
		holes[count].at = offsetof(struct A78, cart.ram) + ram;
		holes[count++].size = sizeof(c->ram) - ram;
	}
	if (!c->ramGuess) {
		holes[count].at = offsetof(struct A78, cart.written);
		holes[count++].size = sizeof(c->written);
	}
	if (!a->saveKey) {
		holes[count].at = offsetof(struct A78, key.data);
		holes[count++].size = sizeof(a->key.data);
	}
	if (!a->hsc) {
		holes[count].at = offsetof(struct A78, hscRam);
		holes[count++].size = sizeof(a->hscRam);
	}
	// The YM2151 is the XM's
	if (!a->xm) {
		holes[count].at = offsetof(struct A78, ym);
		holes[count++].size = sizeof(a->ym);
	}
	holes[count].at = offsetof(struct A78, colors);
	holes[count++].size = sizeof(a->colors);
	blipStateHoles(offsetof(struct A78, blip), holes + count);
	count += 2;
	holes[count].at = offsetof(struct A78, page);
	holes[count++].size = sizeof(a->page);
	return count;
}

// The struct's part of a state; the XM's RAM follows it
static size_t keptSize(const struct A78* a) {
	struct StateHole holes[STATE_HOLES];
	int const count = stateHoles(a, holes);
	return stateKeptSize(STATE_WHOLE, holes, count);
}

static size_t stateSize(void* console) {
	struct A78* a = console;
	return keptSize(a) + (a->xm ? 0x20000 : 0);
}

static bool stateSave(void* console, uint8_t* data) {
	struct A78* a = console;
	struct StateHole holes[STATE_HOLES];
	int const count = stateHoles(a, holes);
	stateKeptSave(data, a, STATE_WHOLE, holes, count);
	stateClear(data, offsetof(struct A78, cart.rom), sizeof(a->cart.rom), holes, count);
	stateClear(data, offsetof(struct A78, rom), sizeof(a->rom), holes, count);
	if (a->xm) {
		memcpy(data + keptSize(a), a->xmRam, 0x20000);
	}
	return true;
}

// A state brought into the range this console can be in, or false if it is for another game or
// another setup (region, expansions, controllers)
static bool loaded(struct A78* s, const struct A78* a) {
	struct A78Cart* c = &s->cart;
	const struct A78Cart* live = &a->cart;
	STATE_BOOL(s->pal);
	STATE_BOOL(s->xm);
	STATE_BOOL(s->hsc);
	STATE_BOOL(s->saveKey);
	if (c->size != live->size || c->type != live->type || c->kind != live->kind || s->pal != a->pal || s->xm != a->xm
		|| s->hsc != a->hsc || s->saveKey != a->saveKey) {
		return false;
	}
	// What the header and the board set
	c->rom = s->rom = a->rom;
	c->romAt4000 = live->romAt4000;
	c->bank6At4000 = live->bank6At4000;
	c->mirrorRam = live->mirrorRam;
	c->ramSize = live->ramSize;
	c->pokeyAt = live->pokeyAt;
	c->ramGuess = live->ramGuess;
	s->lines = a->lines;
	s->height = a->height;
	// A page is read through its bank, so a bank starts on a page
	for (int i = 0; i < 6; i++) {
		if (c->map[i] != A78_UNMAPPED && c->size % 0x100 == 0 && (c->map[i] % c->size) & 0xFF) {
			return false;
		}
	}
	if (c->kind == A78_SOUPER && c->size >= 0x4000) {
		c->souperBank %= c->size / 0x4000;
	}
	c->vBank &= 0x7000;
	c->dBank &= 0x7000;
	struct Maria* m = &s->maria;
	STATE_BELOW(m->active, 2);
	m->offset &= 15;
	m->holey &= 3;
	m->readMode &= 3;
	for (int i = 0; i < 2; i++) {
		for (int x = 0; x < 160; x++) {
			m->lineRam[i][x] &= 0x1F;
		}
	}
	bool* const flags[] = { &m->nmi, &m->dmaOn, &m->colorKill, &m->twoByteChars, &m->kangaroo, &m->writeMode, &m->vblank,
		&s->dmaDone, &s->wsync, &s->frameDone, &s->mariaFetch, &s->ymUsed, &s->inptLocked, &s->biosRefused };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		STATE_BOOL(*flags[i]);
	}
	STATE_WITHIN(s->line, 0, s->lines - 1);
	STATE_WITHIN(s->lineClock, 0, LINE_CLOCKS);
	STATE_WITHIN(s->cycleClocks, 0, 3);
	STATE_BELOW(s->soundStep, 3);
	STATE_WITHIN(s->soundLevel, -(1 << 24), 1 << 24);
	STATE_WITHIN(s->ymLevel, -(1 << 24), 1 << 24);
	// The YM2151 catches up to MARIA's clock a frame at a time at most
	if (s->ymUsed && s->time - s->ymTime > 1u << 30 && s->time > s->ymTime) {
		s->ymTime = s->time - (1u << 30);
	}
	STATE_BELOW(s->ymRemainder, 7159090);
	m6502Loaded(&s->cpu);
	riotLoaded(&s->riot);
	tiaSoundLoaded(&s->tia);
	pokeyLoaded(&s->pokey);
	ym2151Loaded(&s->ym);
	saveKeyLoaded(&s->key, a->key.writeCycles);
	blipLoaded(&s->blip, a->blip.factor);
	return true;
}

static bool stateLoad(void* console, const uint8_t* data, size_t size) {
	struct A78* a = console;
	size_t const xm = a->xm ? 0x20000 : 0;
	// 1.3 and earlier saved the whole of it
	bool const whole = size == STATE_WHOLE + xm;
	if (!whole && size != stateSize(a)) {
		return false;
	}
	struct A78* s = malloc(sizeof(*s));
	if (!s) {
		return false;
	}
	if (whole) {
		memcpy(s, data, STATE_WHOLE);
	} else {
		// The holes keep what this console has: unused memory, and buffers with nothing in them
		struct StateHole holes[STATE_HOLES];
		int const count = stateHoles(a, holes);
		memcpy(s, a, STATE_WHOLE);
		stateKeptLoad(s, data, STATE_WHOLE, holes, count);
	}
	bool ok = loaded(s, a);
	if (ok) {
		if (a->xmRam) {
			memcpy(a->xmRam, data + size - xm, 0x20000);
		}
		if (a->jit) {
			jitReloading(a->jit, a->ram, s->ram, sizeof(a->ram));
		}
		memcpy(a, s, STATE_WHOLE);
	}
	free(s);
	if (!ok) {
		return false;
	}
	pages(a);
	if (a->jit) {
		jitMapAll(a);
	}
	a->ticks = a->done;
	return true;
}

static uint8_t* memory(void* console, enum AtrMemory which, size_t* size) {
	struct A78* a = console;
	if (which == ATR_MEMORY_CART_RAM) {
		// What shows at $4000-$7FFF
		*size = a->cart.ramSize > 0x4000 ? 0x4000 : a->cart.ramSize;
		return *size ? a->cart.ram : NULL;
	}
	if (which == ATR_MEMORY_SAVE && a->saveKey) {
		*size = sizeof(a->key.data);
		return a->key.data;
	}
	if (which == ATR_MEMORY_SAVE && a->hsc) {
		*size = sizeof(a->hscRam);
		return a->hscRam;
	}
	if (which != ATR_MEMORY_RAM) {
		return NULL;
	}
	*size = sizeof(a->ram);
	return a->ram;
}

const struct AtrCore a78Core = {
	.system = ATR_7800, .name = "Atari 7800", .create = create, .destroy = destroy, .reset = reset, .run = run,
	.video = video, .audio = audio, .fps = fps, .stateSize = stateSize, .stateSave = stateSave,
	.stateLoad = stateLoad, .memory = memory,
};
