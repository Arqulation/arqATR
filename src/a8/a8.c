/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a8.h"
#include "common/state.h"
#include "cpu/jit.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The Atari 5200 and the 400/800/XL/XE computers (a8.h). ANTIC walks a display list a scan line at
// a time, stealing the CPU's cycles for what it fetches; GTIA adds the players and missiles, sorts
// out priority and records collisions. A scan line is 114 machine cycles, and is drawn whole at the
// cycle WSYNC releases the CPU, so a display list interrupt's writes land on the line they would.

enum { LINE_CYCLES = 114, WIDTH = A8_WIDTH, HEIGHT = A8_HEIGHT, FIRST_LINE = A8_FIRST_LINE, LEFT_CLOCK = 32, DMA_LINES = A8_DMA_LINES };
enum { LINE_END_CLOCK = LEFT_CLOCK + WIDTH / 2 };

// --- GTIA

enum { COLPM0, COLPM1, COLPM2, COLPM3, COLPF0, COLPF1, COLPF2, COLPF3, COLBK };

// The players and missiles: each has a shift register, loaded from its GRAF latch when the beam
// reaches its HPOS, that puts out its top bit each colour clock and shifts every one, two or four
// clocks as the size says. A size change takes effect partway through (size 2 sticks halfway, as
// GTIA does), a GRAF write shows from the next load, and an HPOS reached again reloads it, after
// Altirra's model. Returns the players' bits, and the missiles' in the top four.
static uint8_t spriteStep(struct Gtia* g, int x) {
	static const uint8_t next[4][4] = { { 0, 0, 0, 0 }, { 1, 0, 1, 0 }, { 0, 2, 2, 0 }, { 1, 2, 3, 0 } };
	uint8_t out = 0;
	for (int i = 0; i < 8; i++) {
		int pos = i < 4 ? g->hposp[i] : g->hposm[i - 4];
		if (!g->shift[i] && x != pos) {
			continue;
		}
		if (x == pos) {
			if (g->shiftState[i]) {
				g->shiftState[i] = 0;
				g->shift[i] <<= 1;
			}
			g->shift[i] |= i < 4 ? g->grafp[i] : (uint8_t) ((g->grafm >> ((i - 4) * 2) & 3) << 6);
		}
		out |= (g->shift[i] >> 7) << i;
		int size = i < 4 ? g->sizep[i] & 3 : g->sizem >> ((i - 4) * 2) & 3;
		g->shiftState[i] = next[size][g->shiftState[i]];
		if (!g->shiftState[i]) {
			g->shift[i] <<= 1;
		}
	}
	return out;
}

// spriteStep over the colour clocks from to to, one object at a time (each object's shifter goes
// its own way, and GTIA's registers hold still through the stretch), its bits or'd into out[x]
// when out is given: the same bits and shifters as spriteStep clock by clock
static void spriteSpan(struct Gtia* g, int from, int to, uint8_t* out) {
	static const uint8_t next[4][4] = { { 0, 0, 0, 0 }, { 1, 0, 1, 0 }, { 0, 2, 2, 0 }, { 1, 2, 3, 0 } };
	for (int i = 0; i < 8; i++) {
		int const pos = i < 4 ? g->hposp[i] : g->hposm[i - 4];
		uint8_t shift = g->shift[i], state = g->shiftState[i];
		if (!shift && (pos < from || pos >= to)) {
			continue;
		}
		uint8_t const graf = i < 4 ? g->grafp[i] : (uint8_t) ((g->grafm >> ((i - 4) * 2) & 3) << 6);
		const uint8_t* const step = next[i < 4 ? g->sizep[i] & 3 : g->sizem >> ((i - 4) * 2) & 3];
		for (int x = from; x < to; x++) {
			if (!shift && x != pos) {
				if (pos <= x || pos >= to) {
					break;
				}
				x = pos;
			}
			if (x == pos) {
				if (state) {
					state = 0;
					shift <<= 1;
				}
				shift |= graf;
			}
			if (out) {
				out[x] |= (uint8_t) ((shift >> 7) << i);
			}
			state = step[state];
			if (!state) {
				shift <<= 1;
			}
		}
		g->shift[i] = shift;
		g->shiftState[i] = state;
	}
}

// Runs the players' and missiles' shifters on to a colour clock of the line without drawing
static void spritesTo(struct A8* a, int clock) {
	if (a->spriteClock < clock) {
		spriteSpan(&a->gtia, a->spriteClock, clock, NULL);
		a->spriteClock = clock;
	}
}

// The first clock from x (before to) where out has an object
static inline int nextObject(const uint8_t* out, int x, int to) {
	for (; x + 8 <= to; x += 8) {
		uint64_t eight;
		memcpy(&eight, out + x, sizeof(eight));
		if (eight) {
			return x + (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ ? __builtin_ctzll(eight) : __builtin_clzll(eight)) / 8;
		}
	}
	while (x < to && !out[x]) {
		x++;
	}
	return x;
}

// Draws colour clocks from to to of the line with GTIA's registers as they are now
static void drawRange(struct A8* a, const struct Playfield* pf, int from, int to) {
	struct Gtia* g = &a->gtia;
	int y = a->antic.line - FIRST_LINE;
	spritesTo(a, from);
	uint32_t* out = y >= 0 && y < HEIGHT ? a->pixels + (size_t) y * WIDTH : NULL;
	bool const kept = out && a->lineKept[y];
	if (out) {
		a->lineKept[y] = false;
	}
	bool fifth = g->prior & 0x10;
	int mode = g->prior >> 6;
	// Pseudo mode E: a high resolution line that began (cycle 16) in a GTIA mode stays low
	// resolution when PRIOR leaves it, each pair of bits picking PF0-PF3
	bool pseudo = a->pseudoE && !(g->prior & 0xC0) && pf->hiresLine;
	bool hires = pf->hiresLine && !pseudo;
	// The players' and missiles' bits for each clock of the stretch
	uint8_t objs[LINE_END_CLOCK + 8];
	memset(objs + from, 0, (size_t) (to - from));
	spriteSpan(g, from, to, objs);
	// Without a player or missile on a clock, nothing collides and an ordinary line's pixel is its
	// playfield colour
	bool plain = !(g->prior & 0xC0) && !hires;
	// A stretch with no object showing, on a plain line, is its playfield's colours
	uint32_t pixel[9], lit[9], value[16];
	// On a plain line, a clock with the same objects and register as the one before it, on the
	// same side of the collision window, has its colour and collisions too
	unsigned lastKey = ~0u;
	uint32_t lastColour = 0;
	if (!pseudo) {
		for (int r = 0; r < 9; r++) {
			pixel[r] = a->colors[g->color[r]];
		}
		if (mode) {
			for (int v = 0; v < 16; v++) {
				static const uint8_t regs[16] = { COLPM0, COLPM1, COLPM2, COLPM3, COLPF0, COLPF1, COLPF2, COLPF3, COLBK,
					COLBK, COLBK, COLBK, COLPF0, COLPF1, COLPF2, COLPF3 };
				uint8_t bk = g->color[COLBK];
				value[v] = a->colors[mode == 1 ? (bk & 0xF0) | v
						: mode == 3 ? (v ? (v << 4 | (bk & 0x0F)) : bk & 0xF0)
						: g->color[regs[v]]];
			}
		} else if (hires) {
			for (int r = 0; r < 9; r++) {
				lit[r] = a->colors[(g->color[r] & 0xF0) | (g->color[COLPF1] & 0x0F)];
			}
		}
	}
	for (int x = from; x < to; x++) {
		if (!pseudo) {
			if (!objs[x]) {
				// No object here: no collisions, and the playfield's own colours
				int stop = nextObject(objs, x, to);
				if (out) {
					uint32_t* o = out + (x - LEFT_CLOCK) * 2;
					if (plain && x == LEFT_CLOCK && stop == LINE_END_CLOCK) {
						// A whole line with nothing on it stays as it was if it would be drawn the same
						if (!kept || memcmp(a->lineRegs[y], pf->reg + x, WIDTH / 2)
							|| memcmp(a->lineColours[y], pixel, sizeof(a->lineColours[y]))) {
							a8FillClocks(o, pf->reg + x, pixel, stop - x);
							memcpy(a->lineRegs[y], pf->reg + x, WIDTH / 2);
							memcpy(a->lineColours[y], pixel, sizeof(a->lineColours[y]));
						}
						a->lineKept[y] = true;
					} else if (plain) {
						a8FillClocks(o, pf->reg + x, pixel, stop - x);
					} else if (mode) {
						const uint8_t* v = pf->value + x - (mode == 2);
						for (int i = 0; i < stop - x; i++) {
							o[2 * i] = o[2 * i + 1] = value[v[i]];
						}
					} else {
						for (int i = 0; i < stop - x; i++) {
							uint8_t r = pf->reg[x + i], h = pf->hires[x + i];
							o[2 * i] = h & 2 ? lit[r] : pixel[r];
							o[2 * i + 1] = h & 1 ? lit[r] : pixel[r];
						}
					}
				}
				if (stop >= to) {
					break;
				}
				x = stop;
			}
		}
		uint8_t reg = pf->reg[x];
		if (pseudo && reg == COLPF2) {
			reg = (uint8_t) (COLPF0 + (pf->hires[x] & 3));
		}
		uint8_t objects4 = objs[x];
		if (!objects4 && plain) {
			if (out) {
				out[(x - LEFT_CLOCK) * 2] = out[(x - LEFT_CLOCK) * 2 + 1] = a->colors[g->color[reg]];
			}
			continue;
		}
		unsigned const key = (unsigned) objects4 << 8 | (unsigned) reg << 1 | (x >= 0x22 && x < 0xDE);
		if (plain && key == lastKey) {
			if (out) {
				out[(x - LEFT_CLOCK) * 2] = out[(x - LEFT_CLOCK) * 2 + 1] = lastColour;
			}
			continue;
		}
		uint8_t p = objects4 & 15, m = objects4 >> 4;
		// The playfield as collisions see it: one bit for each of PF0-PF3
		uint8_t field = reg >= COLPF0 && reg <= COLPF3 ? 1 << (reg - COLPF0) : 0;
		if (hires) {
			field = pf->hires[x] ? 4 : 0;
		}
		if (g->prior & 0xC0) {
			// The GTIA modes: 9 and 11 collide with nothing, 10 with PF0-PF3 for its values
			// 4-7 and 12-15
			uint8_t v = pf->value[x - ((g->prior & 0xC0) == 0x80)];
			field = (g->prior & 0xC0) == 0x80 && (v & 4) ? 1 << (v & 3) : 0;
		}
		// Collisions count only between the horizontal blanks ($22-$DD)
		for (int i = 0; i < 4 && x >= 0x22 && x < 0xDE; i++) {
			if (m >> i & 1) {
				g->mpf[i] |= field;
				g->mpl[i] |= p;
			}
			if (p >> i & 1) {
				g->ppf[i] |= field;
				g->ppl[i] |= p & ~(1 << i);
			}
		}
		if (!out) {
			lastKey = plain ? key : lastKey;
			continue;
		}
		// Missiles take their players' colours, or with the fifth player enabled PF3's
		uint8_t objects = p;
		bool five = false;
		if (fifth) {
			five = m;
		} else {
			objects |= m;
		}
		uint8_t color;
		uint8_t fieldReg = reg;
		if (five) {
			fieldReg = COLPF3;
		}
		// Priority: which of players 0-1, players 2-3, playfields 0-1 and playfields 2-3 is in front
		bool p01 = objects & 3, p23 = objects & 12;
		bool pf01 = fieldReg == COLPF0 || fieldReg == COLPF1, pf23 = fieldReg == COLPF2 || fieldReg == COLPF3;
		if (hires) {
			pf01 = false;
			pf23 = fieldReg == COLPF2 || fieldReg == COLPF3;
		}
		uint8_t order = g->prior & 15;
		bool showP01, showP23;
		if (order & 8) {
			showP01 = p01 && !pf01;
			showP23 = p23 && !pf01 && !p01;
		} else if (order & 4) {
			showP01 = p01 && !pf01 && !pf23;
			showP23 = p23 && !pf01 && !pf23 && !p01;
		} else if (order & 2) {
			showP01 = p01;
			showP23 = p23 && !p01 && !pf01 && !pf23;
		} else {
			showP01 = p01;
			showP23 = p23 && !p01;
		}
		if (showP01) {
			color = g->color[objects & 1 ? COLPM0 : COLPM1];
			if ((g->prior & 0x20) && (objects & 3) == 3) {
				color = g->color[COLPM0] | g->color[COLPM1];
			}
		} else if (showP23) {
			color = g->color[objects & 4 ? COLPM2 : COLPM3];
			if ((g->prior & 0x20) && (objects & 12) == 12) {
				color = g->color[COLPM2] | g->color[COLPM3];
			}
		} else {
			color = g->color[fieldReg];
		}
		bool object = showP01 || showP23;
		uint32_t left, right;
		if (mode && !object && !five) {
			// The GTIA modes: sixteen brightnesses of the background's hue, nine registers, or
			// sixteen hues at the background's brightness
			// (Mode 10's pixels come a colour clock later than 9's and 11's)
			uint8_t v = pf->value[x - (mode == 2)];
			if (mode == 1) {
				color = (g->color[COLBK] & 0xF0) | v;
			} else if (mode == 3) {
				color = v ? (v << 4 | (g->color[COLBK] & 0x0F)) : g->color[COLBK] & 0xF0;
			} else {
				static const uint8_t regs[16] = { COLPM0, COLPM1, COLPM2, COLPM3, COLPF0, COLPF1, COLPF2, COLPF3, COLBK,
					COLBK, COLBK, COLBK, COLPF0, COLPF1, COLPF2, COLPF3 };
				color = g->color[regs[v]];
			}
			left = right = a->colors[color];
		} else if (hires && !mode) {
			// A lit high resolution pixel is whatever is under it at PF1's brightness
			uint8_t lit = (color & 0xF0) | (g->color[COLPF1] & 0x0F);
			left = a->colors[pf->hires[x] & 2 ? lit : color];
			right = a->colors[pf->hires[x] & 1 ? lit : color];
		} else {
			left = right = a->colors[color];
		}
		if (plain) {
			lastKey = key;
			lastColour = left;
		}
		out[(x - LEFT_CLOCK) * 2] = left;
		out[(x - LEFT_CLOCK) * 2 + 1] = right;
	}
	a->spriteClock = to;
}

// --- ANTIC

static inline uint8_t anticRead(struct A8* a, uint16_t address);

static const uint8_t modeHeight[16] = { 1, 1, 8, 10, 8, 16, 8, 16, 8, 4, 4, 2, 1, 2, 1, 1 };
// Bytes a row takes at the normal width
static const uint8_t modeBytes[16] = { 0, 0, 40, 40, 40, 40, 20, 20, 10, 10, 20, 20, 20, 40, 40, 40 };

// Starts the next row of the display list; gives the cycles its fetches take
// How often each mode fetches as the DMA clock turns: never, or every 8, 4 or 2 cycles
static const uint8_t fetchRate[16] = { 0, 0, 3, 3, 3, 3, 2, 2, 1, 1, 2, 2, 2, 3, 3, 3 };

// The DMA clock's bit for a cycle at a fetch rate (Altirra's kClockPattern)
static inline uint8_t clockBit(int rate, int phase) {
	return (uint8_t) (rate == 1 ? 1 << (phase & 7) : rate == 2 ? 0x11 << (phase & 3) : rate == 3 ? 0x55 << (phase & 1) : 0);
}

static inline uint8_t rotl8(uint8_t v, int n) {
	n &= 7;
	return n ? (uint8_t) (v << n | v >> (8 - n)) : v;
}

// A new instruction sizes the clock to its mode: a blank line stops it, the slowest rate takes up
// bits latent from the last line's end, and the faster ones repeat what is left of it
static void clockNewMode(struct A8* a, uint8_t mode) {
	switch (fetchRate[mode]) {
	case 0:
		a->pfClock = 0;
		break;
	case 1:
		a->pfClock |= a->pfClockEnding;
		break;
	case 2:
		a->pfClock = (uint8_t) ((a->pfClock & 15) * 0x11);
		break;
	default:
		a->pfClock = (uint8_t) ((a->pfClock & 3) * 0x55);
		break;
	}
}

// At a line's end the clock gains the bit its fetches started on and loses the one they stopped
// on (not when DMA was turned off before the stop), then turns by two, a line being 114 cycles.
// The vertical blank stops it.
static void clockLineEnd(struct A8* a) {
	struct Antic* n = &a->antic;
	if (n->line >= 248) {
		a->pfClock = 0;
		return;
	}
	uint8_t mode = n->instruction & 15;
	a->pfClockEnding = 0;
	if (mode < 2) {
		return;
	}
	int rate = fetchRate[mode];
	int start = a->pfStart - (mode >= 8 ? 2 : 0), end = a->pfEnd - (mode >= 8 ? 2 : 0);
	if (a->pfEnd > a->pfStart) {
		// A fetch late enough that a slower mode on the next line takes its bit up
		int danger = end - (16 >> rate) - 109;
		if (danger >= 0) {
			a->pfClockEnding = (uint8_t) (clockBit(rate, 7) >> (4 - danger) & 0x38);
		}
	}
	if (a->pfStart < 114) {
		a->pfClock |= clockBit(rate, start);
	}
	if (a->pfLatchEnd || (n->dmactl & 3)) {
		a->pfClock &= (uint8_t) ~clockBit(rate, end);
	}
	a->pfClock = rotl8(a->pfClock, 6);
}

// The row's bytes, fetched on its first line at the width DMACTL sets (or the next wider when the
// row scrolls sideways)
static int rowFetch(struct A8* a) {
	struct Antic* n = &a->antic;
	int width = n->dmactl & 3;
	if (width && (n->instruction & 0x10) && width < 3) {
		width++;
	}
	static const uint8_t scale[4] = { 0, 4, 5, 6 };
	n->rowBytes = modeBytes[n->instruction & 15] * scale[width] / 5;
	a->pfRowAddr = n->scan;
	// A page at a time where ANTIC sees the CPU's page
	for (int i = 0; i < n->rowBytes;) {
		uint16_t at = (uint16_t) ((n->scan & 0xF000) | ((n->scan + i) & 0xFFF));
		int run = 0x100 - (at & 0xFF);
		run = run < n->rowBytes - i ? run : n->rowBytes - i;
		const uint8_t* page = a->anticPage[at >> 8];
		if (page) {
			memcpy(n->row + i, page + (at & 0xFF), (size_t) run);
		} else {
			for (int k = 0; k < run; k++) {
				n->row[i + k] = anticRead(a, (uint16_t) (at + k));
			}
		}
		i += run;
	}
	n->scan = (n->scan & 0xF000) | ((n->scan + n->rowBytes) & 0xFFF);
	return n->rowBytes;
}

static int nextRow(struct A8* a) {
	struct Antic* n = &a->antic;
	int cost = 0;
	if (n->waitVblank || !(n->dmactl & 0x20)) {
		// No fetch: the last instruction goes on, its rows and DLI and all (a JVB's as single
		// blank lines), its playfield fetched again from where the last row stopped
		uint8_t ir = n->instruction, mode = ir & 15;
		n->rowLine = 0;
		n->rowLast = mode == 0 ? ir >> 4 & 7 : mode == 1 ? 0 : modeHeight[mode] - 1;
		n->rowDli = ir & 0x80;
		n->rowBytes = 0;
		n->rowStopVscroll = false;
		if (n->waitVblank) {
			return 0;
		}
		clockNewMode(a, mode);
		return mode >= 2 ? rowFetch(a) : 0;
	}
	uint8_t ir = anticRead(a, n->dlist);
	n->dlist = (n->dlist & 0xFC00) | ((n->dlist + 1) & 0x3FF);
	cost++;
	a->dma[1] = 1;
	uint8_t mode = ir & 15;
	clockNewMode(a, mode);
	n->instruction = ir;
	n->rowDli = ir & 0x80;
	n->rowLine = 0;
	n->rowBytes = 0;
	bool scrolls = false;
	if (mode == 0) {
		n->rowLast = ir >> 4 & 7;
	} else if (mode == 1) {
		uint16_t low = anticRead(a, n->dlist);
		uint16_t to = low | anticRead(a, (n->dlist & 0xFC00) | ((n->dlist + 1) & 0x3FF)) << 8;
		n->dlist = to;
		cost += 2;
		a->dma[6] = a->dma[7] = 1;
		n->rowLast = 0;
		if (ir & 0x40) {
			// Jump and wait for the vertical blank: blank lines until then, each with a DLI if
			// the JVB has one
			n->waitVblank = true;
			n->instruction = ir & ~0x4F;
		}
	} else {
		if (ir & 0x40) {
			uint16_t low = anticRead(a, n->dlist);
			n->scan = low | anticRead(a, (n->dlist & 0xFC00) | ((n->dlist + 1) & 0x3FF)) << 8;
			n->dlist = (n->dlist & 0xFC00) | ((n->dlist + 2) & 0x3FF);
			cost += 2;
			a->dma[6] = a->dma[7] = 1;
		}
		n->rowLast = modeHeight[mode] - 1;
		scrolls = ir & 0x20;
	}
	// Vertical scrolling: the first scrolled row starts VSCROL lines in, and the row after the
	// last one ends there (VSCROL as it is at cycle 6 of each of its lines)
	n->rowStopVscroll = false;
	if (scrolls && !n->vscrolling) {
		n->rowLine = n->vscrol & 15;
	} else if (!scrolls && n->vscrolling && mode != 1) {
		n->rowLast = n->vscrol & 15;
		n->rowStopVscroll = true;
	}
	n->vscrolling = scrolls;
	if (mode >= 2) {
		cost += rowFetch(a);
	}
	return cost;
}

// Makes the playfield of the current scan line from the row's bytes
// A character's row of glyph: from memory, or for a fetch at cycle 106 or later (which takes no
// cycle) whatever was left on the bus
static uint8_t glyphAt(struct A8* a, int i, uint16_t address) {
	if (i < 48 && (a->virtMask >> i & 1)) {
		return a->virtByte[i];
	}
	return anticRead(a, address);
}

// The four-colour text modes' registers for each row of a glyph, with PF2 or (an inverse
// character) PF3 for its 11 pixels
static uint8_t fourColours[2][256][4];

// The 20 column text modes' registers for each row of a glyph in each of the four colours
static uint8_t oneColour[4][256][8];
// The map modes' registers for a byte: four pixels of two bits over 4, 8 or 16 colour clocks, or
// eight of one bit over 8
static uint8_t mapFour4[256][4], mapFour8[256][8], mapFour16[256][16], mapTwo8[256][8];

static void fourColourTable(void) {
	for (int byte = 0; byte < 256; byte++) {
		for (int k = 0; k < 16; k++) {
			uint8_t v = byte >> (6 - (k / 4) * 2) & 3;
			mapFour16[byte][k] = v ? COLPF0 + v - 1 : COLBK;
		}
		for (int k = 0; k < 8; k++) {
			uint8_t v = byte >> (6 - (k / 2) * 2) & 3;
			mapFour8[byte][k] = v ? COLPF0 + v - 1 : COLBK;
			mapTwo8[byte][k] = byte >> (7 - k) & 1 ? COLPF0 : COLBK;
		}
		for (int k = 0; k < 4; k++) {
			uint8_t v = byte >> (6 - k * 2) & 3;
			mapFour4[byte][k] = v ? COLPF0 + v - 1 : COLBK;
		}
	}
	for (int colour = 0; colour < 4; colour++) {
		for (int glyph = 0; glyph < 256; glyph++) {
			for (int k = 0; k < 8; k++) {
				oneColour[colour][glyph][k] = glyph >> (7 - k) & 1 ? COLPF0 + colour : COLBK;
			}
		}
	}
	for (int inverse = 0; inverse < 2; inverse++) {
		for (int glyph = 0; glyph < 256; glyph++) {
			for (int k = 0; k < 4; k++) {
				uint8_t v = glyph >> (6 - k * 2) & 3;
				fourColours[inverse][glyph][k] = v == 0 ? COLBK : v == 1 ? COLPF0 : v == 2 ? COLPF1 : inverse ? COLPF3 : COLPF2;
			}
		}
	}
}

// A byte's 4, 8 or 16 colour clocks, each size copied as a whole
static inline void copyClocks(uint8_t* to, const uint8_t* from, int count) {
	if (count == 4) {
		memcpy(to, from, 4);
	} else if (count == 8) {
		memcpy(to, from, 8);
	} else {
		memcpy(to, from, 16);
	}
}

// What a line shaped by stray clock bits shows (Altirra's abnormal decode): a shifter takes a
// byte where the decode pattern says and shifts on every cycle, and the ring's read position moves
// where the pattern says two cycles on; before the start, the stray bits drive both. Bytes read
// from slots 48-62 are $FF.
static void strayDecode(struct A8* a, struct Playfield* pf) {
	struct Antic* n = &a->antic;
	uint8_t mode = n->instruction & 15;
	int width = n->dmactl & 3;
	int rate = fetchRate[mode];
	int start = a->pfStart, end = a->pfEnd;
	static const uint8_t starts[4] = { 0, 64, 48, 32 }, ends[4] = { 0, 192, 208, 224 };
	int from = starts[width], to = ends[width];
	int delay = (n->instruction & 0x10) ? n->hscrol & 1 : 0;
	int lead = mode >= 8 ? 4 : 6;
	uint8_t clock = a->pfClock, decode = a->pfDecode;
	uint8_t decode2 = decode & (uint8_t) ~clockBit(rate, 0);
	bool slow = mode == 6 || mode == 7 || (mode >= 10 && mode <= 12);
	uint8_t shifter = 0;
	int offset = 0;
	if ((end < 106 ? end : 106) <= start) {
		return;
	}
	// The glyphs, from the character fetches in turn (those before cycle 10 are cleared then)
	uint8_t glyphs[116];
	int glyphCount = 0, glyphNext = 0;
	if (mode <= 7) {
		int row = mode == 5 || mode == 7 ? n->rowLine >> 1 : n->rowLine & 7;
		if (n->chactl & 4) {
			row ^= 7;
		}
		uint16_t base = (uint16_t) (((n->chbase & (mode <= 5 ? 0xFC : 0xFE)) << 8) + row);
		uint8_t mask = mode <= 5 ? 0x7F : 0x3F;
		int read = 0;
		for (int c = 7; c < 114; c++) {
			if (!a->pfChar[c]) {
				continue;
			}
			uint8_t code = read >= 48 ? 0xFF : n->row[read];
			read = (read + 1) % 63;
			glyphs[glyphCount++] = c < 10 ? 0 : c >= 106 ? a->pfStrayBus[c]
				: anticRead(a, (uint16_t) (base + (code & mask) * 8));
		}
	}
	for (int x = 1; x < start; x++) {
		int bit = (x + 6) & 7;
		if (mode == 8 || mode == 9) {
			if (clock & (0x55 << (bit & 1))) {
				shifter <<= 2;
			}
		} else {
			shifter <<= slow ? 2 : 4;
		}
		if (clock >> bit & 1) {
			shifter |= offset >= 48 ? 0xFF : n->row[offset];
		}
		bool move = x + 2 >= start ? decode >> ((x + 2 - start) & 7) & 1 : clock >> ((bit + 2) & 7) & 1;
		if (move && x >= 5) {
			offset = (offset + 1) % 63;
		}
	}
	offset = (offset + 62) % 63;
	pf->hiresLine = mode == 2 || mode == 3 || mode == 15;
	uint8_t c = 0xFF, invert = 0, colour = 0;
	bool high = false;
	for (int x = start; x < end; x++) {
		int bit = (x - start) & 7;
		bool load = decode >> bit & 1;
		if (mode == 8) {
			if (decode & (0x55 << (bit & 1))) {
				shifter <<= 2;
			}
		} else if (mode == 9) {
			shifter <<= 1;
		} else {
			shifter <<= slow ? 2 : 4;
		}
		if (load && mode <= 7) {
			if (offset < 48) {
				c = n->row[offset];
				invert = (c & 0x80) && (n->chactl & 2) ? 0xFF : 0;
				high = c & 0x80;
				colour = c >> 6;
			}
			uint8_t d = glyphNext < glyphCount ? glyphs[glyphNext] : 0;
			glyphNext++;
			if (mode == 2 || mode == 3) {
				uint8_t keep = (c & 0x80) && (n->chactl & 1) ? 0 : 0xFF;
				if (mode == 2 && (n->rowLine & 14) == 8) {
					keep = 0;
				} else if (mode == 3) {
					uint8_t rows = n->rowLine >= 2 ? 0xFF : 0;
					if ((n->rowLine & 6) == 0 && (c & 0x60) != 0x60) {
						rows ^= 0xFF;
					}
					keep &= rows;
				}
				d &= keep;
			}
			shifter |= d;
		} else if (load) {
			shifter |= offset >= 48 ? 0xFF : n->row[offset];
		}
		if ((x + 2 >= end ? decode2 : decode) >> ((bit + 2) & 7) & 1) {
			offset = (offset + 1) % 63;
		}
		// Two colour clocks a cycle: a register for each, and for the high resolution modes
		// their half-clock pixels
		uint8_t regs[2], fine[2] = { 0, 0 };
		uint8_t out = mode == 2 || mode == 3 ? (uint8_t) (shifter ^ invert) : shifter;
		for (int k = 0; k < 2; k++) {
			uint8_t two = out >> (6 - 2 * k) & 3, one = shifter >> (7 - k) & 1;
			switch (mode) {
			case 2:
			case 3:
			case 15:
				regs[k] = COLPF2;
				fine[k] = two;
				break;
			case 4:
			case 5:
				regs[k] = two == 3 && high ? COLPF3 : two ? COLPF0 + two - 1 : COLBK;
				break;
			case 6:
			case 7:
				regs[k] = one ? COLPF0 + colour : COLBK;
				break;
			case 8:
			case 10:
				regs[k] = shifter >> 6 ? COLPF0 + (shifter >> 6) - 1 : COLBK;
				break;
			case 9:
				regs[k] = shifter >> 7 ? COLPF0 : COLBK;
				break;
			case 11:
			case 12:
				regs[k] = one ? COLPF0 : COLBK;
				break;
			default:
				regs[k] = two ? COLPF0 + two - 1 : COLBK;
				break;
			}
		}
		for (int k = 0; k < 2; k++) {
			int at = 2 * (x + lead) + delay + k;
			if (at >= from && at < to && at < 228) {
				pf->reg[at] = regs[k];
				if (pf->hiresLine) {
					pf->hires[at] = fine[k];
					pf->value[at] = out >> 4;
				}
			}
		}
	}
}

static void playfield(struct A8* a, struct Playfield* pf) {
	struct Antic* n = &a->antic;
	uint8_t mode = n->instruction & 15;
	int width = n->dmactl & 3;
	// The bytes shown come from ANTIC's line buffer, whatever the row fetched: a row whose
	// first line fetched nothing shows what an earlier one left there
	static const uint8_t scale[4] = { 0, 4, 5, 6 };
	int shown = modeBytes[mode] * scale[(n->instruction & 0x10) && width < 3 ? width + 1 : width] / 5;
	if (pf == &a->pf && (mode < 2 || !width) && a->pfBlank) {
		return;
	}
	if (a->pfDecode && mode >= 2 && width) {
		if (pf == &a->pf) {
			a->pfBlank = a->pfKeyed = false;
		}
		memset(pf->reg, COLBK, sizeof(pf->reg));
		memset(pf->hires, 0, sizeof(pf->hires));
		memset(pf->value, 0, sizeof(pf->value));
		pf->hiresLine = false;
		strayDecode(a, pf);
		return;
	}
	if (pf == &a->pf) {
		a->pfBlank = mode < 2 || !width;
		bool map = mode >= 8 && width;
		uint8_t key[sizeof(a->pfKey)] = { n->instruction, (uint8_t) width, n->hscrol, (uint8_t) shown };
		if (map) {
			memcpy(key + 4, n->row, (size_t) shown);
			if (a->pfKeyed && !memcmp(key, a->pfKey, 4 + (size_t) shown)) {
				return;
			}
			memcpy(a->pfKey, key, sizeof(key));
		}
		a->pfKeyed = map;
	}
	memset(pf->reg, COLBK, sizeof(pf->reg));
	memset(pf->hires, 0, sizeof(pf->hires));
	memset(pf->value, 0, sizeof(pf->value));
	pf->hiresLine = mode == 2 || mode == 3 || mode == 15;
	if (mode < 2 || !width) {
		pf->hiresLine = false;
		return;
	}
	// Colour clocks the playfield covers, and where the fetched data starts
	static const uint8_t starts[4] = { 0, 64, 48, 32 };
	static const uint8_t ends[4] = { 0, 192, 208, 224 };
	int from = starts[width], to = ends[width], data = from;
	if (n->instruction & 0x10) {
		int fetched = width < 3 ? width + 1 : 3;
		data = starts[fetched] + (n->hscrol & 15);
	}
	int line = n->rowLine;
	// Colour clocks per byte
	int perByte = mode == 2 || mode == 3 || mode == 4 || mode == 5 || mode == 13 || mode == 14 || mode == 15 ? 4
		: mode == 8 ? 16 : 8;
	if (mode >= 4 && mode <= 14) {
		// The modes without high resolution: each byte's (or glyph row's) registers from a table
		int row = mode == 5 || mode == 7 ? line >> 1 : line;
		if (n->chactl & 4) {
			row = 7 - row;
		}
		uint16_t base = (uint16_t) (((n->chbase & (mode <= 5 ? 0xFC : 0xFE)) << 8) + (row & 7));
		if (mode >= 8) {
			// The map modes: each byte's registers straight from its table, the bytes wholly on
			// the line without a check each
			const uint8_t* table = mode == 8 ? mapFour16[0] : mode == 10 ? mapFour8[0]
				: mode == 13 || mode == 14 ? mapFour4[0] : mapTwo8[0];
			int const end = to < 228 ? to : 228;
			int first = data >= from ? 0 : (from - data + perByte - 1) / perByte;
			int last = end >= data ? (end - data) / perByte : 0;
			first = first < shown ? first : shown;
			last = last < shown ? last : shown;
			last = last > first ? last : first;
			for (int i = 0; i < first; i++) {
				const uint8_t* regs = table + n->row[i] * perByte;
				int x = data + i * perByte;
				for (int k = 0; k < perByte; k++) {
					if (x + k >= from && x + k < end) {
						pf->reg[x + k] = regs[k];
					}
				}
			}
			uint8_t* at = &pf->reg[data + first * perByte];
			if (perByte == 4) {
				for (int i = first; i < last; i++, at += 4) {
					memcpy(at, table + n->row[i] * 4, 4);
				}
			} else if (perByte == 8) {
				for (int i = first; i < last; i++, at += 8) {
					memcpy(at, table + n->row[i] * 8, 8);
				}
			} else {
				for (int i = first; i < last; i++, at += 16) {
					memcpy(at, table + n->row[i] * 16, 16);
				}
			}
			for (int i = last; i < shown; i++) {
				const uint8_t* regs = table + n->row[i] * perByte;
				int x = data + i * perByte;
				for (int k = 0; k < perByte; k++) {
					if (x + k >= from && x + k < end) {
						pf->reg[x + k] = regs[k];
					}
				}
			}
			return;
		}
		for (int i = 0; i < shown; i++) {
			uint8_t byte = n->row[i];
			int x = data + i * perByte;
			const uint8_t* regs;
			switch (mode) {
			case 4:
			case 5:
				regs = fourColours[byte >> 7][glyphAt(a, i, base + (byte & 0x7F) * 8)];
				break;
			case 6:
			case 7:
				regs = oneColour[byte >> 6][glyphAt(a, i, base + (byte & 0x3F) * 8)];
				break;
			case 8:
				regs = mapFour16[byte];
				break;
			case 10:
				regs = mapFour8[byte];
				break;
			case 13:
			case 14:
				regs = mapFour4[byte];
				break;
			default:
				regs = mapTwo8[byte];
				break;
			}
			if (x >= from && x + perByte <= to && x + perByte <= 228) {
				copyClocks(&pf->reg[x], regs, perByte);
				continue;
			}
			for (int k = 0; k < perByte; k++) {
				if (x + k >= from && x + k < to && x + k < 228) {
					pf->reg[x + k] = regs[k];
				}
			}
		}
		return;
	}
	for (int i = 0; i < shown; i++) {
		uint8_t byte = n->row[i];
		int x = data + i * perByte;
		// The high resolution modes: four colour clocks of PF2, each with two half-clock pixels
		uint8_t regs[4];
		uint8_t fine[4];
		if (pf->hiresLine) {
			memset(fine, 0, sizeof(fine));
		}
		switch (mode) {
		case 2:
		case 3: {
			// 40 column text: eight pixels of one bit, inverse or blank with the top bit
			uint8_t glyph = 0;
			int row = line;
			bool show = true;
			if (mode == 3) {
				// Ten lines: the lower case quarter of the set has its descenders below
				if ((byte & 0x60) == 0x60) {
					show = line >= 2;
					row = line >= 8 ? line - 8 : line;
				} else {
					show = line < 8;
				}
			}
			if (n->chactl & 4) {
				row = 7 - (row & 7);
			}
			if (show) {
				glyph = glyphAt(a, i, ((n->chbase & 0xFC) << 8) + (byte & 0x7F) * 8 + (row & 7));
			}
			if (byte & 0x80) {
				if (n->chactl & 1) {
					glyph = 0;
				}
				if (n->chactl & 2) {
					glyph ^= 0xFF;
				}
			}
			for (int k = 0; k < 4; k++) {
				regs[k] = COLPF2;
				fine[k] = glyph >> (6 - k * 2) & 3;
			}
			break;
		}
		default:
			// Mode F: eight high resolution pixels
			for (int k = 0; k < 4; k++) {
				regs[k] = COLPF2;
				fine[k] = byte >> (6 - k * 2) & 3;
			}
			break;
		}
		// The GTIA modes read the same bits four at a time
		if (x >= from && x + 4 <= to && x + 4 <= 228) {
			memcpy(&pf->reg[x], regs, 4);
			if (pf->hiresLine) {
				memcpy(&pf->hires[x], fine, 4);
				pf->value[x] = pf->value[x + 1] = byte >> 4;
				pf->value[x + 2] = pf->value[x + 3] = byte & 15;
			}
			continue;
		}
		for (int k = 0; k < 4; k++) {
			int at = x + k;
			if (at >= from && at < to && at < 228) {
				pf->reg[at] = regs[k];
				if (pf->hiresLine) {
					pf->hires[at] = fine[k];
					pf->value[at] = k < 2 ? byte >> 4 : byte & 15;
				}
			}
		}
	}
}

// Player and missile DMA: a byte for each from PMBASE's page, every line or every other
static int spriteDma(struct A8* a) {
	struct Antic* n = &a->antic;
	struct Gtia* g = &a->gtia;
	int cost = 0;
	bool single = n->dmactl & 0x10;
	int line = n->line;
	uint16_t base = (n->pmbase & (single ? 0xF8 : 0xFC)) << 8;
	// VDELAY keeps an object's byte from loading on even lines (for half-line positioning at
	// double height; it holds at single height too)
	if ((n->dmactl & 0x0C) && (g->gractl & 1)) {
		uint8_t v = anticRead(a, single ? base + 0x300 + line : base + 0x180 + (line >> 1));
		uint8_t keep = 0;
		for (int i = 0; i < 4; i++) {
			if (!(line & 1) && (g->vdelay >> i & 1)) {
				keep |= 3 << (i * 2);
			}
		}
		g->grafm = (g->grafm & keep) | (v & ~keep);
		cost++;
	}
	if ((n->dmactl & 0x08) && (g->gractl & 2)) {
		for (int i = 0; i < 4; i++) {
			if ((g->vdelay >> (4 + i) & 1) && !(line & 1)) {
				continue;
			}
			g->grafp[i] = anticRead(a, single ? base + 0x400 + i * 0x100 + line : base + 0x200 + i * 0x80 + (line >> 1));
		}
		cost += 4;
	}
	return cost;
}

static void sound(struct A8* a) {
	// GTIA's speaker, the computers' key click and buzzer
	int level = a->pokey.level * 500 + (a->speaker ? 4000 : 0);
	if (level != a->soundLevel) {
		uint32_t at = (uint32_t) (a->antic.line * LINE_CYCLES + a->cycle);
		if (a->frameDone) {
			// The frame's last instruction ran on into the next frame
			at += (uint32_t) a->lines * LINE_CYCLES;
		}
		blipDelta2(&a->blip, at, level - a->soundLevel, level - a->soundLevel);
		a->soundLevel = level;
	}
}

// Where the playfield's fetches start and stop on the line for a DMACTL (114 for none): text modes
// from 18 at normal width (26 narrow, 10 wide), the bitmap modes two cycles later, HSCROL moving
// them on; a row that scrolls sideways fetches at the next width up. Those at or past cycle 106
// take no cycle from the CPU, but still move ANTIC along the row ("virtual DMA")
static void pfEdges(const struct A8* a, uint8_t dmactl, int* start, int* end) {
	const struct Antic* n = &a->antic;
	uint8_t mode = n->instruction & 15;
	int width = dmactl & 3;
	*start = *end = 114;
	if (mode < 2 || !width) {
		return;
	}
	bool scrolls = n->instruction & 0x10;
	if (scrolls && width < 3) {
		width++;
	}
	static const int offsets[4] = { 0, 8, 0, -8 }, lengths[4] = { 0, 64, 80, 96 };
	*start = (mode < 8 ? 18 : 20) + offsets[width] + (scrolls ? (n->hscrol & 15) >> 1 : 0);
	*end = *start + lengths[width];
}

// Lays the playfield's fetches from a cycle of the line on: its names or bitmap (on a row's first
// line) every 2, 4 or 8 cycles from the start to the end, and a text mode's character data three
// cycles after each name, on every line
static void lateFetches(struct A8* a) {
	uint8_t late = 0;
	for (int c = 107; c < LINE_CYCLES; c++) {
		if (a->pfName[c - 1] | a->pfChar[c - 1]) {
			late |= (uint8_t) (1 << (c - 107));
		}
	}
	a->lateFetch = late;
}

static void pfFill(struct A8* a, int from) {
	uint8_t mode = a->antic.instruction & 15;
	for (int c = from; c < 116; c++) {
		a->pfName[c] = a->pfChar[c] = 0;
	}
	if (mode >= 2 && a->pfActive) {
		int step = mode == 8 || mode == 9 ? 8 : mode == 6 || mode == 7 || (mode >= 10 && mode <= 12) ? 4 : 2;
		for (int c = a->pfStart; c < a->pfEnd; c += step) {
			if (c >= from && a->pfFirst) {
				a->pfName[c] = 1;
			}
			if (mode <= 7 && c + 3 >= from && c + 3 < 116) {
				a->pfChar[c + 3] = 1;
			}
		}
	}
	lateFetches(a);
}

// Nine refresh cycles every 4 from 25, each on the next free cycle
static void refreshCycles(uint8_t* map) {
	int r = 24;
	for (int x = 25; x < 61; x += 4) {
		if (r >= x) {
			continue;
		}
		for (r = x; r < 107; r++) {
			if (!map[r]) {
				map[r++] = 1;
				break;
			}
		}
	}
}

// The cycles ANTIC takes on this line, after Altirra's map: the missiles at 0, the display list at
// 1 (and its address at 6 and 7), the players at 2-5, the playfield's fetches (none with the
// playfield off, which leaves them virtual), and the refresh
static void dmaCompose(struct A8* a) {
	uint8_t* map = a->dma;
	bool on = a->antic.dmactl & 3;
	for (int c = 0; c < 116; c++) {
		map[c] = c < 8 ? a->dmaFixed[c] : 0;
		if (c < 106 && on) {
			map[c] |= a->pfName[c] | a->pfChar[c];
		}
	}
	refreshCycles(map);
	a->freeStale = true;
}

// The row's bytes are those its fetches took: recounted, and fetched again from the row's
// address, when the fetches change
static void pfRefetch(struct A8* a) {
	struct Antic* n = &a->antic;
	if (!a->pfFirst || (n->instruction & 15) < 2) {
		return;
	}
	int count = 0;
	for (int c = 0; c < 116; c++) {
		count += a->pfName[c];
	}
	if (count == n->rowBytes) {
		return;
	}
	uint16_t at = a->pfRowAddr;
	for (int i = n->rowBytes; i < count; i++) {
		n->row[i] = anticRead(a, (at & 0xF000) | ((at + i) & 0xFFF));
	}
	n->rowBytes = count;
	n->scan = (at & 0xF000) | ((at + count) & 0xFFF);
}

static void strayMark(uint8_t* mark, int from, int to, uint8_t clock) {
	for (int c = from > 0 ? from : 0; c < to && c < 114; c++) {
		if (clock >> (c & 7) & 1) {
			mark[c] = 1;
		}
	}
}

// A line on the DMA clock (Altirra's UpdateDMAPattern): stray bits fetch before the start, the
// start adds its bit, the stop takes its own away, and what is left fetches on to the line's end.
// A fetch at cycle 0, past 105 or with the playfield off takes no cycle; in cycles 1-6 one takes
// the cycle but fills no byte.
static void strayMap(struct A8* a) {
	struct Antic* n = &a->antic;
	uint8_t mode = n->instruction & 15;
	int rate = fetchRate[mode];
	int start = a->pfStart, end = a->pfEnd;
	memset(a->pfName, 0, sizeof(a->pfName));
	memset(a->pfChar, 0, sizeof(a->pfChar));
	a->pfDecode = 0;
	if (mode >= 2 && a->pfClock) {
		uint8_t clock = (mode >= 8 ? rotl8(a->pfClock, 2) : a->pfClock) | clockBit(rate, start);
		a->pfDecode = rotl8(clock, 8 - (start & 7));
	}
	if (mode >= 2 && a->pfActive && start < end) {
		uint8_t names[116] = { 0 };
		uint8_t clock = mode >= 8 ? rotl8(a->pfClock, 2) : a->pfClock;
		strayMark(names, 0, start, clock);
		clock |= clockBit(rate, start);
		strayMark(names, start, end, clock);
		clock &= (uint8_t) ~clockBit(rate, end);
		strayMark(names, end, 114, clock);
		// Names on a row's first line; its last line takes them up again at cycle 112
		int from = a->pfFirst ? 0 : n->rowLine == n->rowLast ? 112 : 114;
		memcpy(a->pfName + from, names + from, (size_t) (114 - from));
		if (mode <= 7) {
			clock = rotl8(a->pfClock, 3);
			strayMark(a->pfChar, 0, start + 3, clock);
			clock |= clockBit(rate, start + 3);
			strayMark(a->pfChar, start + 3, end + 3, clock);
			clock &= (uint8_t) ~clockBit(rate, end + 3);
			strayMark(a->pfChar, end + 3, 114, clock);
		}
	}
	uint8_t* map = a->dma;
	bool on = n->dmactl & 3;
	for (int c = 0; c < 116; c++) {
		map[c] = c < 8 ? a->dmaFixed[c] : 0;
		if (on && c >= 1 && c < 106 && (a->pfName[c] | a->pfChar[c])) {
			map[c] = 1;
		}
	}
	refreshCycles(map);
	a->freeStale = true;
	a->dmaKept = false;
	lateFetches(a);
}

// The line's bytes into the ring, in its fetches' order: the write position starts again at
// cycle 7 (and at 48 when the last line of a row takes up its names at 112); a fetch taking no
// cycle gets what is on the bus as it comes
static void strayRefetch(struct A8* a) {
	struct Antic* n = &a->antic;
	uint16_t at = a->pfLineAddr;
	int w = 0, off = 0;
	bool on = n->dmactl & 3;
	for (int c = 0; c < 114; c++) {
		if (c == 7) {
			w = 0;
		}
		if (c == 112 && !a->pfFirst) {
			w = 48;
		}
		a->pfSlot[c] = 0xFF;
		if (!a->pfName[c]) {
			continue;
		}
		if (c >= 7 && c < 106 && on) {
			n->row[w] = anticRead(a, (at & 0xF000) | ((at + off) & 0xFFF));
		} else if (c == 0 || c >= 106 || !on) {
			a->pfSlot[c] = (uint8_t) w;
		} else if (!a->dmaFixed[c]) {
			off++;
			continue;
		}
		w = (w + 1) % 63;
		off++;
	}
	n->scan = (at & 0xF000) | ((at + off) & 0xFFF);
}

static void freeCycles(struct A8* a);

static void dmaMap(struct A8* a, bool firstLine) {
	struct Antic* n = &a->antic;
	uint8_t* map = a->dma;
	if ((n->dmactl & 0x0C) && n->line >= FIRST_LINE && n->line < 248) {
		map[0] = 1;
	}
	if ((n->dmactl & 0x08) && n->line >= FIRST_LINE && n->line < 248) {
		map[2] = map[3] = map[4] = map[5] = 1;
	}
	a->virtMask = 0;
	a->pfFirst = firstLine;
	a->pfLatchStart = a->pfLatchEnd = false;
	a->pfActive = true;
	pfEdges(a, n->dmactl, &a->pfStart, &a->pfEnd);
	a->pfLineAddr = firstLine ? a->pfRowAddr : n->scan;
	a->pfDecode = 0;
	a->pfStray = a->pfClock != 0;
	if (a->pfStray) {
		memcpy(a->dmaFixed, map, sizeof(a->dmaFixed));
		strayMap(a);
		strayRefetch(a);
		return;
	}
	// Most lines take the same cycles as the one before: its map is kept, unless DMACTL or HSCROL
	// redrew it partway along
	uint8_t key[12];
	memcpy(key, map, 8);
	key[8] = n->instruction & 15;
	key[9] = firstLine;
	key[10] = (uint8_t) a->pfStart;
	key[11] = (uint8_t) a->pfEnd;
	if (a->dmaKept && !memcmp(key, a->dmaKey, sizeof(key))) {
		memcpy(a->dma, a->dmaKeptMap, sizeof(a->dma));
	} else {
		// Lines of a few kinds taking turns: their maps are kept too, each made from its key alone
		struct DmaLine* kept = NULL;
		for (int i = 0; i < a->dmaLineCount; i++) {
			if (!memcmp(key, a->dmaLines[i].key, sizeof(key))) {
				kept = &a->dmaLines[i];
				break;
			}
		}
		if (kept) {
			memcpy(a->dmaFixed, map, sizeof(a->dmaFixed));
			memcpy(a->dma, kept->dma, sizeof(a->dma));
			memcpy(a->pfName, kept->name, sizeof(a->pfName));
			memcpy(a->pfChar, kept->chr, sizeof(a->pfChar));
			memcpy(a->freeCycle, kept->freeCycle, sizeof(a->freeCycle));
			memcpy(a->freeUpTo, kept->freeUpTo, sizeof(a->freeUpTo));
			a->lateFetch = kept->lateFetch;
			a->freeStale = false;
		} else {
			memcpy(a->dmaFixed, map, sizeof(a->dmaFixed));
			pfFill(a, 0);
			dmaCompose(a);
			freeCycles(a);
			kept = &a->dmaLines[a->dmaLineNext];
			a->dmaLineNext = (uint8_t) ((a->dmaLineNext + 1) % DMA_LINES);
			if (a->dmaLineCount < DMA_LINES) {
				a->dmaLineCount++;
			}
			memcpy(kept->key, key, sizeof(key));
			memcpy(kept->dma, a->dma, sizeof(a->dma));
			memcpy(kept->name, a->pfName, sizeof(a->pfName));
			memcpy(kept->chr, a->pfChar, sizeof(a->pfChar));
			memcpy(kept->freeCycle, a->freeCycle, sizeof(a->freeCycle));
			memcpy(kept->freeUpTo, a->freeUpTo, sizeof(a->freeUpTo));
			kept->lateFetch = a->lateFetch;
		}
		memcpy(a->dmaKey, key, sizeof(key));
		memcpy(a->dmaKeptMap, a->dma, sizeof(a->dma));
		a->dmaKept = true;
	}
	pfRefetch(a);
}

// DMACTL written partway along the line: the playfield's fetches start and stop where the new
// width says, unless the beam has passed the point where ANTIC takes each (a cycle before it in
// the text modes, three in the bitmap ones); the start is missed altogether once two (or four)
// cycles before it have gone
static void pfDmactl(struct A8* a) {
	struct Antic* n = &a->antic;
	uint8_t mode = n->instruction & 15;
	int w = a->cycle;
	if (n->line < FIRST_LINE || n->line >= 248 || mode < 2) {
		return;
	}
	int off = mode < 8 ? 1 : 3;
	if (a->pfStart - off <= w) {
		a->pfLatchStart = true;
	}
	if (a->pfEnd - off <= w) {
		a->pfLatchEnd = true;
	}
	if (w >= 106) {
		return;
	}
	int start, end;
	pfEdges(a, n->dmactl, &start, &end);
	if (!a->pfLatchStart) {
		a->pfStart = start;
	}
	if (!a->pfLatchEnd) {
		a->pfEnd = end;
	}
	int late = a->pfStart - (mode < 8 ? 2 : 4);
	a->pfActive = a->pfLatchStart || w <= (late > 10 ? late : 10);
	// A stop moved off the phase of the start is missed: the clock keeps the start's bit
	if (!a->pfStray && a->pfActive && a->pfStart < a->pfEnd) {
		int rate = fetchRate[mode];
		a->pfStray = (clockBit(rate, a->pfStart) & ~clockBit(rate, a->pfEnd)) != 0;
	}
	if (a->pfStray) {
		strayMap(a);
		strayRefetch(a);
		a->pfReady = false;
		return;
	}
	pfFill(a, w + 1);
	dmaCompose(a);
	a->dmaKept = false;
	pfRefetch(a);
}

static void lineStart(struct A8* a) {
	struct Antic* n = &a->antic;
	clockLineEnd(a);
	memset(a->dma, 0, sizeof(a->dma));
	a->pfReady = false;
	a->drawnClock = LEFT_CLOCK;
	a->spriteClock = 0;
	if (n->line == FIRST_LINE) {
		a->vblankBug = false;
		memset(a->gtia.shift, 0, sizeof(a->gtia.shift));
		memset(a->gtia.shiftState, 0, sizeof(a->gtia.shiftState));
	}
	if (n->line == 248) {
		// The vertical blank: the display list waits for the next frame, where the instruction
		// under way now takes up again
		a->nmiLine = 0x40;
		uint8_t last = n->instruction & 15;
		a->vblankBug = last == 2 || last == 3 || last == 15;
		n->prevInstruction = n->instruction;
	}
	if (n->line < FIRST_LINE || n->line >= 248) {
		n->instruction = 0;
		n->rowBytes = 0;
		if (n->line == FIRST_LINE - 1) {
			// (Whether the last row scrolled is kept: a display list running into the vertical
			// blank takes up again in the same scrolling region)
			n->waitVblank = false;
			n->rowLine = n->rowLast = 0;
		}
		dmaMap(a, false);
		return;
	}
	bool firstLine = false;
	// The row counter is four bits: a row started past its last line (VSCROL beyond the mode's
	// height) counts on round to it
	if (n->line == FIRST_LINE || n->rowLine == n->rowLast) {
		if (n->line == FIRST_LINE) {
			n->instruction = n->prevInstruction;
		}
		firstLine = nextRow(a) > 0;
	} else {
		n->rowLine = (n->rowLine + 1) & 15;
	}
	spriteDma(a);
	dmaMap(a, firstLine);
	// Phantom P/M DMA: with display list DMA but no player DMA, GTIA still takes what is on the
	// bus in the player cycles (and, when the display list was read, the instruction as the
	// missiles); with missile DMA but no player DMA, players take the bus a cycle earlier
	a->phantom = 0;
	if ((n->dmactl & 0x2C) == 0x20 && a->dma[1]) {
		a->phantom = 1;
		if (a->gtia.gractl & 1) {
			uint8_t keep = 0;
			for (int i = 0; i < 4; i++) {
				if (!(n->line & 1) && (a->gtia.vdelay >> i & 1)) {
					keep |= 3 << (i * 2);
				}
			}
			a->gtia.grafm = (a->gtia.grafm & keep) | (n->instruction & ~keep);
		}
	} else if ((n->dmactl & 0x0C) == 0x04) {
		a->phantom = 2;
	}
}

// A line is drawn as the beam goes, so a register changed partway along shows from there (the CPU
// runs on the cycles ANTIC leaves it, so its writes land where they do on the console). Off, a
// line is drawn whole at cycle 104 and a change shows from the next line.
enum { MIDLINE = 1 };

// Draws the line up to a colour clock: before a register that changes the picture is written, so
// a change partway along a line shows from where the beam is
static void catchUp(struct A8* a, int clock) {
	if (a->antic.line < FIRST_LINE || a->antic.line >= 248) {
		return;
	}
	if (clock > LINE_END_CLOCK) {
		clock = LINE_END_CLOCK;
	}
	if (clock <= a->drawnClock) {
		return;
	}
	if (!a->pfReady) {
		playfield(a, &a->pf);
		a->pfReady = true;
	}
	drawRange(a, &a->pf, a->drawnClock, clock);
	a->drawnClock = clock;
}

static void lineDraw(struct A8* a) {
	catchUp(a, LINE_END_CLOCK);
	if (a->antic.line >= FIRST_LINE && a->antic.line < 248) {
		spritesTo(a, 228);
	} else if (a->vblankBug && (a->antic.dmactl & 3)) {
		// ANTIC's high resolution bug: a high resolution line just before the vertical blank
		// leaves GTIA running through it, so the players and missiles still collide
		struct Gtia* g = &a->gtia;
		for (int x = 0; x < 228; x++) {
			uint8_t o = spriteStep(g, x);
			uint8_t p = o & 15, m = o >> 4;
			for (int i = 0; i < 4 && x >= 0x22 && x < 0xDE; i++) {
				if (m >> i & 1) {
					g->mpl[i] |= p;
				}
				if (p >> i & 1) {
					g->ppl[i] |= p & ~(1 << i);
				}
			}
		}
	}
}

// A playfield fetch at cycle 106 or later takes no cycle and reads no memory: it gets what the CPU
// put on the bus in that cycle (Altirra's "virtual DMA")
static void virtualFetch(struct A8* a, int c) {
	struct Antic* n = &a->antic;
	uint8_t mode = n->instruction & 15;
	int step = mode == 8 || mode == 9 ? 8 : mode == 6 || mode == 7 || (mode >= 10 && mode <= 12) ? 4 : 2;
	if (a->pfStray) {
		if (a->pfSlot[c] != 0xFF) {
			n->row[a->pfSlot[c]] = a->bus;
		}
		a->pfStrayBus[c] = a->bus;
	} else if (a->pfName[c]) {
		int k = (c - a->pfStart) / step;
		if (k >= 0 && k < 48) {
			n->row[k] = a->bus;
		}
	}
	if (a->pfChar[c]) {
		int k = (c - 3 - a->pfStart) / step;
		if (k >= 0 && k < 48) {
			a->virtByte[k] = a->bus;
			a->virtMask |= (uint64_t) 1 << k;
		}
	}
	a->pfReady = false;
}

static inline bool irqLine(const struct A8* a) {
	return pokeyIrq(&a->pokey) || (a->computer && a8PiaIrq(a));
}

// One machine cycle passes
// POKEY's cycle, the sound it makes and the interrupt line
static inline void pokeyLines(struct A8* a) {
	int before = a->pokey.level;
	pokeyClock(&a->pokey);
	if (a->pokey.level != before) {
		sound(a);
	}
	a->cpu.irq = irqLine(a);
}

// The computers' serial bus and cassette
static inline void serialTicks(struct A8* a) {
	if (a->computer && a8Now(a) >= a->sio.nextByte) {
		a8SioTick(a);
	}
	if (a->tape && a8Now(a) >= a->tapeState.next) {
		a8TapeTick(a);
	}
}

// The next cycle with something of ANTIC's or the line's to do: the phantom player and missile
// DMA (3-7) with GRACTL taking it, VSCROL's row end (6), a display list interrupt or NMI (7-9),
// GTIA's mode changing at 16, a playfield fetch past cycle 106, and the line's end
static inline int nextEvent(const struct A8* a) {
	int c = a->cycle + 1;
	if (c <= 16) {
		const struct Antic* n = &a->antic;
		if (a->phantom && (a->gtia.gractl & 2) && c <= 7) {
			return c > 3 ? c : 3;
		}
		if (c <= 6 && n->rowStopVscroll) {
			return 6;
		}
		if (c <= 7 && (a->nmiLine || (n->line >= FIRST_LINE && n->line < 248 && n->rowDli && n->rowLine == n->rowLast))) {
			return 7;
		}
		if (c <= 9 && a->nmiLine) {
			return c > 8 ? c : 8;
		}
		if (((a->gtia.prior & 0xC0) != 0) != a->pseudoE) {
			return 16;
		}
	}
	c = c > 107 ? c : 107;
	unsigned late = c < LINE_CYCLES ? a->lateFetch >> (c - 107) : 0;
	return late ? c + __builtin_ctz(late) : LINE_CYCLES;
}

// The cycles after this one, up to the next event, in which POKEY stays quiet and no serial or
// tape byte is due: nothing goes on in them but counting, until an I/O access (which may change
// the interrupt line or what is due) calls them off
static inline int calmWithin(const struct A8* a, int quiet) {
	int calm = nextEvent(a) - a->cycle - 1;
	if (quiet < calm) {
		calm = quiet;
	}
	uint64_t const now = a8Now(a);
	if (a->computer && a->sio.nextByte <= now + (uint64_t) calm) {
		calm = a->sio.nextByte > now ? (int) (a->sio.nextByte - now - 1) : 0;
	}
	if (a->tape && a->tapeState.next <= now + (uint64_t) calm) {
		calm = a->tapeState.next > now ? (int) (a->tapeState.next - now - 1) : 0;
	}
	return calm;
}

static inline int calmCycles(const struct A8* a) {
	return calmWithin(a, a->pokey.quiet);
}

// After an I/O access, unless it changed the interrupt line (which the next full cycle passes on)
static inline int calmAfterIo(const struct A8* a) {
	return a->cpu.irq == irqLine(a) ? calmCycles(a) : 0;
}

static void tickFull(struct A8* a);

// One machine cycle passes: a calm one only counts
static inline void tick(struct A8* a) {
	if (a->calm) {
		a->calm--;
		a->cycle++;
		pokeyQuietCycle(&a->pokey);
		return;
	}
	tickFull(a);
}

static void tickFull(struct A8* a) {
	if (a->cycle + 1 < nextEvent(a)) {
		// Nothing of ANTIC's or the line's to look at
		a->cycle++;
		pokeyLines(a);
		a->calm = calmCycles(a);
		serialTicks(a);
		return;
	}
	if (!MIDLINE && a->cycle >= 104) {
		lineDraw(a);
	}
	a->cycle++;
	if (a->phantom && a->cycle >= 3 && a->cycle <= 7) {
		int i = a->cycle - (a->phantom == 1 ? 4 : 3);
		struct Gtia* g = &a->gtia;
		if (i >= 0 && i < 4 && (g->gractl & 2) && ((a->antic.line & 1) || !(g->vdelay >> (4 + i) & 1))) {
			g->grafp[i] = a->bus;
		}
	}
	if (a->cycle >= 107 && a->cycle < 117 && (a->pfName[a->cycle - 1] | a->pfChar[a->cycle - 1])) {
		virtualFetch(a, a->cycle - 1);
	}
	if (a->cycle == 16) {
		a->pseudoE = (a->gtia.prior & 0xC0) != 0;
	}
	if (a->cycle >= 6 && a->cycle <= 7) {
		struct Antic* n = &a->antic;
		if (a->cycle == 6 && n->rowStopVscroll) {
			n->rowLast = n->vscrol & 15;
		}
		// A display list interrupt comes on the last line of its row
		if (a->cycle == 7 && !a->nmiLine && n->line >= FIRST_LINE && n->line < 248 && n->rowDli
			&& n->rowLine == n->rowLast) {
			a->nmiLine = 0x80;
		}
	}
	if (a->nmiLine && a->cycle >= 7 && a->cycle <= 9) {
		// The vertical blank and display list interrupts: NMIST shows them at cycle 7, and the
		// NMI comes at cycle 8 if NMIEN allowed it at 7, or at 9 if it was written on 7
		struct Antic* n = &a->antic;
		if (a->cycle == 7) {
			n->nmist = (n->nmist & 0x20) | a->nmiLine;
			a->nmiEarly = n->nmien;
		} else if (a->cycle == 8) {
			if (a->nmiLine & a->nmiEarly) {
				a->cpu.nmi = true;
				a->nmiLine = 0;
			}
			a->nmiEarly = n->nmien;
		} else {
			if (a->nmiLine & a->nmiEarly) {
				a->cpu.nmi = true;
			}
			a->nmiLine = 0;
		}
	}
	pokeyLines(a);
	if (a->cycle >= LINE_CYCLES) {
		lineDraw(a);
		a->cycle = 0;
		if (++a->antic.line >= a->lines) {
			a->antic.line = 0;
			a->frameStart += (uint64_t) a->lines * LINE_CYCLES;
			a->frameDone = true;
		}
		lineStart(a);
	}
	a->calm = calmCycles(a);
	serialTicks(a);
}

// One CPU cycle. WSYNC pulls RDY two cycles after the write, but not on a write cycle, which RDY
// can't stop (so a read-modify-write of WSYNC finishes first); the CPU then waits for cycle 105.
// ANTIC's fetch cycles hold it too, on reads and writes alike (the 6502C's HALT stops it either
// way), until a cycle of its own comes.
static inline __attribute__((always_inline)) void cycle(struct A8* a, bool read) {
	if (a->wsyncAt && read && a8Now(a) + 1 >= a->wsyncAt) {
		a->wsyncAt = 0;
		if (a->cycle != 104) {
			while (a->cycle != 104) {
				tick(a);
			}
			// The held cycle repeats, sampling the interrupt lines each time: one raised while
			// it waited counts as seen a cycle before this one ends
			a->cpu.intNow = a->cpu.nmi || (a->cpu.irq && !(a->cpu.p & FLAG_I));
		}
	}
	tick(a);
	while (a->dma[a->cycle]) {
		tick(a);
	}
}

// --- The bus

static uint8_t keyCode(const struct A8* a, bool* down) {
	// The keypad of the controller CONSOL selects
	static const uint8_t codes[15] = { 0x3F, 0x3D, 0x3B, 0x37, 0x35, 0x33, 0x2F, 0x2D, 0x2B, 0x27, 0x25, 0x23, 0x39,
		0x31, 0x29 };
	uint32_t keys = a->input.port[a->gtia.consol & 3].buttons / A52_KEY;
	for (int i = 0; i < 15; i++) {
		if (keys >> i & 1) {
			*down = true;
			return codes[i];
		}
	}
	*down = false;
	return 0xFF;
}

static uint8_t gtiaRead(struct A8* a, uint16_t address) {
	struct Gtia* g = &a->gtia;
	uint8_t reg = address & 0x1F;
	if (reg < 16 && MIDLINE) {
		// The collisions so far along this line count
		catchUp(a, 2 * a->cycle);
	}
	if (reg < 4) {
		return g->mpf[reg] & 15;
	}
	if (reg < 8) {
		return g->ppf[reg - 4] & 15;
	}
	if (reg < 12) {
		return g->mpl[reg - 8] & 15;
	}
	if (reg < 16) {
		return g->ppl[reg - 12] & 15;
	}
	if (reg < 20) {
		// TRIG0-3: the fire buttons; on the XL/XE TRIG3 says a cartridge is in
		if (a->computer && reg == 19 && a->xl) {
			return a->cartKind != A8_CART_NONE && !a->cartOff && !(a->cartKind == A8_CART_SIC && (a->cartBank & 0x40));
		}
		if (a->computer && reg >= 18 && a->xl) {
			return 1;
		}
		return a->input.port[reg - 16].buttons & A52_FIRE ? 0 : 1;
	}
	if (reg == 0x14) {
		return a->pal ? 0x01 : 0x0F;
	}
	if (reg == 0x1F) {
		if (a->computer) {
			// The console keys read low while down, as does a line the computer pulls low; the
			// speaker's bit and the rest read 0
			uint32_t keys = a->input.console & 7;
			if (a->holdOption) {
				keys |= A8_OPTION;
			}
			if (a->holdStart) {
				keys |= A8_START;
			}
			return 0x07 & ~(keys | (g->consol & 7));
		}
		return g->consol & 15;
	}
	return 0x0F;
}

static void gtiaWrite(struct A8* a, uint16_t address, uint8_t value) {
	struct Gtia* g = &a->gtia;
	uint8_t reg = address & 0x1F;
	if (reg != 0x1F && MIDLINE) {
		// The beam is two colour clocks along for each cycle of the line; a write takes effect a
		// few clocks on, as far as its register's place in GTIA's pipeline (after Altirra): HPOS
		// 5, the sizes, graphics and HITCLR 3, PRIOR 2, the colours 1
		static const uint8_t delays[32] = { 5, 5, 5, 5, 5, 5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 1, 1, 1, 1, 1, 1,
			1, 1, 1, 2, 0, 0, 3, 0 };
		catchUp(a, 2 * a->cycle + delays[reg]);
	}
	if (reg < 4) {
		g->hposp[reg] = value;
	} else if (reg < 8) {
		g->hposm[reg - 4] = value;
	} else if (reg < 12) {
		g->sizep[reg - 8] = value;
	} else if (reg == 12) {
		g->sizem = value;
	} else if (reg < 17) {
		g->grafp[reg - 13] = value;
	} else if (reg == 17) {
		g->grafm = value;
	} else if (reg < 27) {
		g->color[reg - 18] = value & 0xFE;
	} else if (reg == 27) {
		g->prior = value;
	} else if (reg == 28) {
		g->vdelay = value;
	} else if (reg == 29) {
		g->gractl = value;
	} else if (reg == 30) {
		memset(g->mpf, 0, 16);
	} else {
		g->consol = value;
		if (a->computer && a->speaker != !!(value & 8)) {
			a->speaker = value & 8;
			sound(a);
		}
	}
}

// The computers' PORTB as the banks see it: an input bit reads high
static inline uint8_t portB(const struct A8* a) {
	return a->pia.outB | (uint8_t) ~a->pia.ddrB;
}

// The RAM at an address: the 130XE's banks show at $4000-$7FFF when PORTB says so
static inline uint8_t* ramAt(struct A8* a, uint16_t address, bool antic) {
	if (a->xl && address >= 0x4000 && address < 0x8000) {
		uint8_t b = portB(a);
		if (!(b & (antic ? 0x20 : 0x10))) {
			return &a->ram[0x10000 + ((b >> 2) & 3) * 0x4000 + (address - 0x4000)];
		}
	}
	return &a->ram[address];
}

// What the computer's memory shows at an address outside $D000-$D7FF
static uint8_t peekComputer(struct A8* a, uint16_t address, bool antic) {
	uint8_t b = portB(a);
	if (address >= 0x5000 && address < 0x5800 && a->xl && (b & 0x81) == 0x01) {
		// The XL's self test, the OS ROM's hidden $D000-$D7FF
		return a->os[0x1000 + (address - 0x5000)];
	}
	if (address >= 0x8000 && address < 0xC000) {
		uint8_t v;
		if (a8CartRead(a, address, &v)) {
			return v;
		}
		if (address >= 0xA000 && a->haveBasic && (a->xl ? !(b & 2) : a->basicOn)) {
			return a->basic[address - 0xA000];
		}
	}
	if (address >= 0xC000) {
		if (a->xl ? (b & 1) : true) {
			// The OS ROM: 16K from $C000 on the XL/XE, 10K from $D800 on the 400/800
			return a->xl || address >= 0xD800 ? a->os[address - 0xC000] : 0xFF;
		}
	}
	return *ramAt(a, address, antic);
}

static inline uint8_t peek(struct A8* a, uint16_t address) {
	if (a->computer) {
		return peekComputer(a, address, false);
	}
	if (address < 0x4000) {
		return a->ram[address];
	}
	if (address < 0xC000) {
		uint32_t at = a->map[(address - 0x4000) >> 12];
		return at == 0xFFFFFFFFu ? 0xFF : a->rom[at + (address & 0xFFF)];
	}
	if (address >= 0xF800) {
		return a->bios[address & 0x7FF];
	}
	return 0xFF;
}

static inline uint8_t anticRead(struct A8* a, uint16_t address) {
	// ANTIC sees what the CPU does but in $4000-$7FFF (the XE's banks, the XL's self test)
	const uint8_t* page = a->anticPage[address >> 8];
	if (page) {
		return page[address & 0xFF];
	}
	if (a->computer) {
		return address >= 0xD000 && address < 0xD800 ? 0xFF : peekComputer(a, address, true);
	}
	return peek(a, address);
}

// --- The computers' PIA and keyboard

static uint8_t piaRead(struct A8* a, uint16_t address) {
	struct Pia* p = &a->pia;
	switch (address & 3) {
	case 0: {
		if (!(p->pactl & 4)) {
			return p->ddrA;
		}
		// Reading the port clears its interrupt flags
		p->pactl &= 0x3F;
		// Port A: joysticks 1 and 2, a line low for each direction pushed
		uint8_t in = 0xFF;
		for (int i = 0; i < 2; i++) {
			uint32_t b = a->input.port[i].buttons;
			uint8_t pins = (b & A52_UP ? 1 : 0) | (b & A52_DOWN ? 2 : 0) | (b & A52_LEFT ? 4 : 0) | (b & A52_RIGHT ? 8 : 0);
			in &= ~(pins << (i * 4));
		}
		return (in & ~p->ddrA) | (p->outA & p->ddrA);
	}
	case 1:
		if (!(p->pbctl & 4)) {
			return p->ddrB;
		}
		p->pbctl &= 0x3F;
		if (a->xl) {
			return portB(a);
		}
		{
			// The 400/800's port B: joysticks 3 and 4
			uint8_t in = 0xFF;
			for (int i = 0; i < 2; i++) {
				uint32_t b = a->input.port[i + 2].buttons;
				uint8_t pins = (b & A52_UP ? 1 : 0) | (b & A52_DOWN ? 2 : 0) | (b & A52_LEFT ? 4 : 0) | (b & A52_RIGHT ? 8 : 0);
				in &= ~(pins << (i * 4));
			}
			return (in & ~p->ddrB) | (p->outB & p->ddrB);
		}
	case 2:
		return p->pactl;
	default:
		return p->pbctl;
	}
}

// The PIA's IRQ line: CA2's or CB2's flag with its interrupt enabled, as an input
// A control register write: bits 0-5 are written, bits 6-7 are the flags. CA2's flag is set by a
// rise after it was driven low (110) once an input mode watching for a rise (x1x) comes; CB2's by
// its going high (111) after low, once any input mode comes. An output mode clears the flag.
static uint8_t piaControl(uint8_t old, uint8_t value, bool* edge, uint8_t* line, bool portB) {
	uint8_t flags = old & 0xC0;
	if (!portB) {
		switch (value & 0x38) {
		case 0x00:
		case 0x08:
		case 0x28:
			*edge = false;
			break;
		case 0x10:
		case 0x18:
			if (*edge) {
				*edge = false;
				flags |= 0x40;
			}
			break;
		case 0x30:
			*edge = true;
			break;
		}
	} else {
		switch (value & 0x38) {
		case 0x20:
			*edge = false;
			break;
		case 0x28:
			*edge = false;
			*line = 1;
			break;
		case 0x30:
			*edge = false;
			*line = 2;
			break;
		case 0x38:
			if (*line == 2) {
				*edge = true;
			}
			*line = 1;
			break;
		default:
			if (*edge) {
				*edge = false;
				flags |= 0x40;
			}
			*line = 0;
			break;
		}
	}
	if (value & 0x20) {
		flags &= ~0x40;
	}
	return flags | (value & 0x3F);
}

static void piaWrite(struct A8* a, uint16_t address, uint8_t value) {
	struct Pia* p = &a->pia;
	switch (address & 3) {
	case 0:
		if (p->pactl & 4) {
			p->outA = value;
		} else {
			p->ddrA = value;
		}
		break;
	case 1:
		if (p->pbctl & 4) {
			p->outB = value;
		} else {
			p->ddrB = value;
		}
		break;
	case 2:
		p->pactl = piaControl(p->pactl, value, &p->edgeA, &(uint8_t) { 0 }, false);
		// CA2 as an output held low runs the program recorder's motor
		a8TapeMotor(a, (value & 0x38) == 0x30);
		break;
	default: {
		// CB2 as an output (bits 5 and 4 set) is the serial bus's command line, asserted low
		bool before = (p->pbctl & 0x38) == 0x30;
		p->pbctl = piaControl(p->pbctl, value, &p->edgeB, &p->cb2, true);
		bool after = (p->pbctl & 0x38) == 0x30;
		if (before != after) {
			a8SioCommandLine(a, after);
		}
		break;
	}
	}
}

static void pages(struct A8* a);
static void pagesIn(struct A8* a, int from, int to);

static void switch40k(struct A8* a, uint16_t address) {
	// Two banked 4K windows, each with its four hotspots
	if ((address & 0xE000) == 0x4000 && (address & 0xFFF) >= 0xFF6 && (address & 0xFFF) <= 0xFF9) {
		int window = address >> 12 & 1;
		a->map[window] = a->base40k + (window ? 0x4000 : 0) + ((address & 0xFFF) - 0xFF6) * 0x1000;
		pagesIn(a, 0x40, 0xC0);
	}
}

// The 5200's Super Cart: 64K to 512K in 32K banks at $4000
static void mapSuper(struct A8* a) {
	uint32_t bank = a->cartBank % (a->romSize / 0x8000);
	for (int i = 0; i < 8; i++) {
		a->map[i] = bank * 0x8000 + (uint32_t) i * 0x1000;
	}
}

// $BFCx and $BFDx set two bits each of the bank by their address, $BFEx and $BFFx pick the last
static void switchSuper(struct A8* a, uint16_t address) {
	if ((address & 0xFFC0) != 0xBFC0) {
		return;
	}
	uint8_t bank = a->cartBank;
	switch (address & 0x30) {
	case 0x00:
		bank = (uint8_t) ((bank & 0x03) | (address & 0x0C));
		break;
	case 0x10:
		bank = (uint8_t) ((bank & 0x0C) | (address & 0x0C) >> 2);
		break;
	default:
		bank = 0x0F;
	}
	bank = (uint8_t) (bank & (a->romSize / 0x8000 - 1));
	if (bank != a->cartBank) {
		a->cartBank = bank;
		mapSuper(a);
		pagesIn(a, 0x40, 0xC0);
	}
}

// VCOUNT moves on to the next line's count at cycle 111, and on the frame's last line reads its
// count there for a cycle before it goes to 0
static uint8_t vcount(const struct A8* a) {
	int line = a->antic.line;
	if (a->cycle >= 111) {
		line++;
		if (line >= a->lines && a->cycle >= 112) {
			line = 0;
		}
	}
	return (uint8_t) (line >> 1);
}

static uint8_t anticRegRead(struct A8* a, uint16_t address) {
	struct Antic* n = &a->antic;
	switch (address & 15) {
	case 11:
		return vcount(a);
	case 15:
		return n->nmist | 0x1F;
	default:
		return 0xFF;
	}
}

static uint8_t computerRead(struct A8* a, uint16_t address) {
	if (address < 0xD000 || address >= 0xD800) {
		return peekComputer(a, address, false);
	}
	switch (address >> 8) {
	case 0xD0:
		return gtiaRead(a, address);
	case 0xD2: {
		uint8_t v = pokeyRead(&a->pokey, address);
		if ((address & 15) == 15) {
			// SKSTAT bit 4: the serial input line, as a drive's reply or the tape drives it; bit 1
			// clear while a drive's byte comes in
			bool busy;
			bool line = a8SioLine(a, &busy) && (!a->tape || a8TapeLine(a));
			v = (v & ~0x12) | (line ? 0x10 : 0) | (busy ? 0 : 2);
		}
		return v;
	}
	case 0xD3:
		return piaRead(a, address);
	case 0xD4:
		return anticRegRead(a, address);
	case 0xD5:
		return a8CartControlRead(a, address);
	default:
		return 0xFF;
	}
}

// Where a page reads from when it is plain memory, as peek would find it
static const uint8_t* pageAt(struct A8* a, int page) {
	uint16_t address = (uint16_t) (page << 8);
	if (!a->computer) {
		if (page < 0x40) {
			return &a->ram[address];
		}
		if (page < 0xC0) {
			uint32_t at = a->map[(page - 0x40) >> 4];
			bool hotspot = (a->board40k && (page & 0xEF) == 0x4F) || (a->cartKind == A8_CART_SUPER && page == 0xBF);
			return at == 0xFFFFFFFFu || hotspot ? NULL : &a->rom[at + (address & 0xF00)];
		}
		return page >= 0xF8 ? &a->bios[address & 0x700] : NULL;
	}
	if (page >= 0xD0 && page < 0xD8) {
		return NULL;
	}
	uint8_t b = portB(a);
	if (page >= 0x50 && page < 0x58 && a->xl && (b & 0x81) == 0x01) {
		return &a->os[0x1000 + (address - 0x5000)];
	}
	if (page >= 0x80 && page < 0xC0) {
		const uint8_t* at;
		if (a8CartPage(a, address, &at)) {
			return at;
		}
		if (address >= 0xA000 && a->haveBasic && (a->xl ? !(b & 2) : a->basicOn)) {
			return &a->basic[address - 0xA000];
		}
	}
	if (page >= 0xC0 && (a->xl ? (b & 1) : true)) {
		return a->xl || address >= 0xD800 ? &a->os[address - 0xC000] : NULL;
	}
	return ramAt(a, address, false);
}

static void jitMapAt(struct A8* a, unsigned chunk);

// What ANTIC reads in a page: the CPU's page, but in $4000-$7FFF on the computers its own view
// (the XE's banks by ANTIC's bit, the XL's self test as the CPU sees it)
static const uint8_t* anticPageAt(struct A8* a, int page) {
	if (!a->computer || page < 0x40 || page >= 0x80) {
		return a->page[page];
	}
	if (page >= 0x50 && page < 0x58 && a->xl && (portB(a) & 0x81) == 0x01) {
		return &a->os[0x1000 + ((page << 8) - 0x5000)];
	}
	return ramAt(a, (uint16_t) (page << 8), true);
}

// The page tables again for pages from to to, which are all a change can have moved
static void pagesIn(struct A8* a, int from, int to) {
	for (int i = from; i < to; i++) {
		const uint8_t* page = pageAt(a, i);
		if (page != a->page[i]) {
			a->page[i] = page;
			if (a->jit) {
				for (unsigned k = 0; k < 0x100 >> JIT_CHUNK_SHIFT; k++) {
					jitMapAt(a, ((unsigned) i << 8 >> JIT_CHUNK_SHIFT) + k);
				}
			}
		}
		a->anticPage[i] = anticPageAt(a, i);
	}
}

static void pages(struct A8* a) {
	pagesIn(a, 0, 256);
}

// Whether an address is the I/O chips', which may change what calmCycles counted on
static inline bool ioAddress(const struct A8* a, uint16_t address) {
	return a->computer ? (address & 0xF800) == 0xD000 : address >= 0xC000 && address < 0xF000;
}

static inline uint8_t busRead(struct A8* a, uint16_t address) {
	cycle(a, true);
	const uint8_t* page = a->page[address >> 8];
	if (page) {
		a->bus = page[address & 0xFF];
		return a->bus;
	}
	bool const io = ioAddress(a, address);
	if (io) {
		a->calm = 0;
	}
	uint8_t value;
	if (a->computer) {
		value = computerRead(a, address);
	} else if (address < 0xC000 || address >= 0xF800) {
		if (a->board40k) {
			switch40k(a, address);
		} else if (a->cartKind == A8_CART_SUPER) {
			switchSuper(a, address);
		}
		value = peek(a, address);
	} else if (address < 0xD000) {
		value = gtiaRead(a, address);
	} else if (address >= 0xD400 && address < 0xD500) {
		struct Antic* n = &a->antic;
		switch (address & 15) {
		case 11:
			value = vcount(a);
			break;
		case 15:
			value = n->nmist | 0x1F;
			break;
		default:
			value = 0xFF;
			break;
		}
	} else if (address >= 0xE800 && address < 0xF000) {
		if ((address & 15) == 9) {
			bool down;
			value = keyCode(a, &down);
		} else {
			value = pokeyRead(&a->pokey, address);
		}
	} else {
		value = 0xFF;
	}
	a->bus = value;
	if (io) {
		a->calm = calmAfterIo(a);
	}
	return value;
}

static void anticWrite(struct A8* a, uint16_t address, uint8_t value);

static void computerWrite(struct A8* a, uint16_t address, uint8_t value) {
	if (address < 0xD000 || address >= 0xD800) {
		// RAM where no ROM or cartridge shows over it
		uint8_t b = portB(a);
		if (address >= 0xC000 && (!a->xl || (b & 1))) {
			return;
		}
		if (address >= 0x5000 && address < 0x5800 && a->xl && (b & 0x81) == 0x01) {
			return;
		}
		if (address >= 0x8000 && address < 0xC000) {
			uint8_t v;
			if (a8CartRead(a, address, &v)) {
				return;
			}
			if (address >= 0xA000 && a->haveBasic && (a->xl ? !(b & 2) : a->basicOn)) {
				return;
			}
		}
		*ramAt(a, address, false) = value;
		if (a->jitMap && a->jitMap[address]) {
			jitWritten(a->jit, address, 1);
		}
		return;
	}
	switch (address >> 8) {
	case 0xD0:
		gtiaWrite(a, address, value);
		break;
	case 0xD2:
		pokeyWrite(&a->pokey, address, value);
		if ((address & 15) == 13) {
			a8SioSend(a, value);
		}
		if ((address & 15) == 15 && a->tape) {
			a8TapeReceiverReset(a);
		}
		sound(a);
		break;
	case 0xD3: {
		// Only PORTB moves memory: the XL/XE's OS ROM, BASIC, self test and the XE's banks
		uint8_t const before = portB(a);
		piaWrite(a, address, value);
		if (portB(a) != before) {
			pagesIn(a, 0x40, 0x100);
		}
		break;
	}
	case 0xD4:
		anticWrite(a, address, value);
		break;
	case 0xD5:
		a8CartControl(a, address, value);
		pagesIn(a, 0x80, 0xC0);
		break;
	}
}

static inline void store(struct A8* a, uint16_t address, uint8_t value) {
	a->bus = value;
	if (a->computer) {
		computerWrite(a, address, value);
		return;
	}
	if (address < 0x4000) {
		a->ram[address] = value;
		if (a->jitMap && a->jitMap[address]) {
			jitWritten(a->jit, address, 1);
		}
	} else if (address < 0xC000) {
		if (a->board40k) {
			switch40k(a, address);
		} else if (a->cartKind == A8_CART_SUPER) {
			switchSuper(a, address);
		}
	} else if (address < 0xD000) {
		gtiaWrite(a, address, value);
	} else if (address >= 0xD400 && address < 0xD500) {
		anticWrite(a, address, value);
	} else if (address >= 0xE800 && address < 0xF000) {
		pokeyWrite(&a->pokey, address, value);
		sound(a);
	}
}

static inline void busWrite(struct A8* a, uint16_t address, uint8_t value) {
	cycle(a, false);
	if (!ioAddress(a, address)) {
		store(a, address, value);
		return;
	}
	a->calm = 0;
	store(a, address, value);
	a->calm = calmAfterIo(a);
}

static void anticWrite(struct A8* a, uint16_t address, uint8_t value) {
	{
		struct Antic* n = &a->antic;
		switch (address & 15) {
		case 0:
			n->dmactl = value;
			pfDmactl(a);
			break;
		case 1:
			n->chactl = value;
			break;
		case 2:
			n->dlist = (n->dlist & 0xFF00) | value;
			break;
		case 3:
			n->dlist = (n->dlist & 0x00FF) | value << 8;
			break;
		case 4:
			if ((n->hscrol ^ value) & 14 && (n->instruction & 0x10)) {
				// The playfield's fetches move with HSCROL's upper bits, partway along a line too
				n->hscrol = value;
				pfDmactl(a);
			}
			n->hscrol = value;
			break;
		case 5:
			n->vscrol = value;
			break;
		case 7:
			n->pmbase = value;
			break;
		case 9:
			n->chbase = value;
			break;
		case 10:
			// A second write while one waits counts only on cycle 104 (as Altirra has it)
			if (!a->wsyncAt || (a8Now(a) + 1 == a->wsyncAt && a->cycle == 104)) {
				a->wsyncAt = a8Now(a) + 2;
			}
			break;
		case 14:
			n->nmien = value;
			break;
		case 15:
			// NMIRES on cycle 7 doesn't clear the interrupt NMIST is showing then
			n->nmist = 0x1F | (a->cycle == 7 ? a->nmiLine : 0);
			break;
		}
	}
}

#define M6502_BUS struct A8
#define M6502_RD(m, a) busRead(m, a)
#define M6502_WR(m, a, v) busWrite(m, a, v)
#define M6502_NAME(x) a8Cpu##x
#define M6502_CMOS 0
#include "cpu/m6502.inc"

// --- Balanced: reads and writes of plain memory only count their cycles, and the machine runs
// them before the next I/O access and after each instruction

static void freeCycles(struct A8* a) {
	int free = 0;
	for (int c = 0; c < 116; c++) {
		// (Written ahead on every cycle, kept only when the cycle is free; free <= c, so in range)
		a->freeCycle[free] = (uint8_t) c;
		free += !a->dma[c];
		a->freeUpTo[c] = (uint8_t) free;
	}
	a->freeStale = false;
}

static void runOwed(struct A8* a) {
	while (a->owed) {
		if (a->calm && !a->wsyncAt) {
			if (a->freeStale) {
				freeCycles(a);
			}
			// The CPU's cycles, with ANTIC's after each, as far as the calm covers them whole
			int at = a->cycle;
			int fit = a->freeUpTo[at + a->calm] - a->freeUpTo[at];
			int cycles = fit < a->owed ? fit : a->owed;
			if (cycles) {
				int to = a->freeCycle[a->freeUpTo[at] + cycles - 1];
				a->cycle = to;
				a->calm -= to - at;
				a->owed -= cycles;
				a->pokey.quiet -= to - at;
				a->pokey.owedCycles += to - at;
				continue;
			}
		}
		a->owed--;
		cycle(a, true);
	}
}

// The cycles the instructions to come can owe before they need running: the CPU's share of the
// cycles before anything it could see happens. POKEY's sound may change in them; runOwed runs
// those cycles in full. A serial byte's interrupt reaches the CPU a cycle after it arrives.
static void owedFit(struct A8* a) {
	a->owedFit = 0;
	if (a->cpu.irq != irqLine(a)) {
		return;
	}
	int const calm = a->wsyncAt ? 0 : calmWithin(a, pokeyIrqQuiet(&a->pokey));
	if (calm > 0) {
		if (a->freeStale) {
			freeCycles(a);
		}
		a->owedFit = a->freeUpTo[a->cycle + calm] - a->freeUpTo[a->cycle];
	}
}

static inline uint8_t balancedRead(struct A8* a, uint16_t address) {
	const uint8_t* page = a->page[address >> 8];
	if (page) {
		a->owed++;
		a->bus = page[address & 0xFF];
		return a->bus;
	}
	runOwed(a);
	uint8_t const value = busRead(a, address);
	owedFit(a);
	return value;
}

static inline void balancedWrite(struct A8* a, uint16_t address, uint8_t value) {
	if (!ioAddress(a, address)) {
		a->owed++;
		store(a, address, value);
		return;
	}
	runOwed(a);
	busWrite(a, address, value);
	owedFit(a);
}

#undef M6502_RD
#undef M6502_WR
#undef M6502_NAME
#define M6502_RD(m, a) balancedRead(m, a)
#define M6502_WR(m, a, v) balancedWrite(m, a, v)
#define M6502_NAME(x) a8BalancedCpu##x
#include "cpu/m6502.inc"

// --- The recompiler, in Balanced and Fast: compiled code's cycles are owed as Balanced's plain
// accesses are, and it looks at the machine when they no longer fit or after an I/O access

static void jitSync(struct A8* a) {
	a->owed += (int) (a->ticks - a->done);
	a->done = a->ticks;
}

// One instruction on the interpreter, and the owed cycles run if they no longer fit
static void jitStep(struct A8* a) {
	jitSync(a);
	a8BalancedCpuStep(a, &a->cpu);
	if (a->owed > a->owedFit) {
		runOwed(a);
		owedFit(a);
	}
}

static void jitStepAt(void* console) {
	struct A8* a = console;
	jitSync(a);
	a8BalancedCpuStep(a, &a->cpu);
}

static uint64_t jitDue(void* console, bool* leave) {
	struct A8* a = console;
	jitSync(a);
	if (a->owed > a->owedFit) {
		runOwed(a);
		owedFit(a);
	}
	*leave = a->frameDone;
	return a->ticks + (uint64_t) (a->owedFit - a->owed) + 1;
}

static uint64_t jitIoDue(void* console) {
	struct A8* a = console;
	return a->frameDone || a->owed > a->owedFit ? 0 : a->ticks + (uint64_t) (a->owedFit - a->owed) + 1;
}

// A page with nothing plain to it, or an I/O write, as balancedRead and balancedWrite take them
static uint8_t jitRead(void* console, uint16_t address) {
	struct A8* a = console;
	jitSync(a);
	uint8_t value = balancedRead(a, address);
	a->done = ++a->ticks;
	return value;
}

static void jitWrite(void* console, uint16_t address, uint8_t value) {
	struct A8* a = console;
	jitSync(a);
	balancedWrite(a, address, value);
	a->done = ++a->ticks;
}

// Plain memory by 64-byte chunk: what the page table reads, written directly where that is the RAM
static void jitMapAt(struct A8* a, unsigned chunk) {
	unsigned address = chunk << JIT_CHUNK_SHIFT;
	const uint8_t* page = a->page[address >> 8];
	const uint8_t* read = page ? page + (address & 0xFF) : NULL;
	bool ram = read >= a->ram && read < a->ram + sizeof(a->ram);
	jitMapChunk(a->jit, chunk, read, ram ? (uint8_t*) read : NULL, read);
}

static void jitMapAll(struct A8* a) {
	for (unsigned chunk = 0; chunk < JIT_CHUNKS; chunk++) {
		jitMapAt(a, chunk);
	}
}

static void jitStart(struct A8* a) {
	struct JitConsole io = {
		.console = a,
		.cpu = &a->cpu,
		.ticks = &a->ticks,
		.cmos = 0,
		.accessTicks = 1,
		.open = &a->jitOpen,
		.bus = &a->bus,
		.step = jitStepAt,
		.due = jitDue,
		.ioDue = jitIoDue,
		.read = jitRead,
		.write = jitWrite,
	};
	a->done = a->ticks;
	a->jit = jitCreate(&io);
	if (a->jit) {
		jitMapAll(a);
		a->jitMap = jitCodeMap(a->jit);
	}
}

// GTIA's colours: 16 hues around the subcarrier's phase at 16 brightnesses
static void makeColors(struct A8* a) {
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

// The computers: the keyboard's key through POKEY, the paddles' pots, Break and Reset
// The key code for a character typed for the player (letters, digits and what a command needs)
static uint16_t typedKey(char c) {
	static const struct {
		char c;
		uint8_t code;
	} keys[] = {
		{ 'A', 0x3F }, { 'B', 0x15 }, { 'C', 0x12 }, { 'D', 0x3A }, { 'E', 0x2A }, { 'F', 0x38 }, { 'G', 0x3D },
		{ 'H', 0x39 }, { 'I', 0x0D }, { 'J', 0x01 }, { 'K', 0x05 }, { 'L', 0x00 }, { 'M', 0x25 }, { 'N', 0x23 },
		{ 'O', 0x08 }, { 'P', 0x0A }, { 'Q', 0x2F }, { 'R', 0x28 }, { 'S', 0x3E }, { 'T', 0x2D }, { 'U', 0x0B },
		{ 'V', 0x10 }, { 'W', 0x2E }, { 'X', 0x16 }, { 'Y', 0x2B }, { 'Z', 0x17 }, { '0', 0x32 }, { '1', 0x1F },
		{ '2', 0x1E }, { '3', 0x1A }, { '4', 0x18 }, { '5', 0x1D }, { '6', 0x1B }, { '7', 0x33 }, { '8', 0x35 },
		{ '9', 0x30 }, { ' ', 0x21 }, { '\n', 0x0C }, { '"', 0x1E | 0x40 }, { ':', 0x02 | 0x40 }, { ',', 0x20 },
		{ '.', 0x22 },
	};
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		if (keys[i].c == c) {
			return keys[i].code;
		}
	}
	return 0x21;
}

static void updateInputComputer(struct A8* a) {
	uint16_t key = a->input.key;
	uint32_t frame = (uint32_t) (a->frameStart / ((uint64_t) a->lines * 114));
	if (a->typing && !a->typing[a->typed] && a->typingNext && a->tapeState.started && !a->tapeState.motor) {
		// Loaded: the next line once the tape has been still a second
		if (++a->typeWait >= 60) {
			a->typing = a->typingNext;
			a->typingNext = NULL;
			a->typed = 0;
		}
	} else {
		a->typeWait = 0;
	}
	if (a->typing && a->typing[a->typed] && frame >= 300 && !key) {
		// A character at a time, each once the OS has taken the last from CH: down for four
		// frames, then up
		if (a->typeHeld < 4) {
			if (a->typeHeld || a->ram[0x2FC] == 0xFF) {
				key = A8_KEY_DOWN | typedKey(a->typing[a->typed]);
				a->typeHeld++;
			}
		} else if (++a->typeHeld >= 8) {
			a->typeHeld = 0;
			a->typed++;
		}
	}
	if (a->tape && !a->tapeState.started && a->holdStart == 0 && !key && !(a->typing && a->typing[a->typed])) {
		// The OS beeps and waits for a key before it starts the tape: tap the space bar
		if (frame % 60 < 4 && frame < 1500) {
			key = A8_KEY_DOWN | 0x21;
		}
	}
	pokeyKey(&a->pokey, key & A8_KEY_DOWN, (uint8_t) key);
	a->pokey.shiftDown = (key & A8_KEY_DOWN) && (key & A8_KEY_SHIFT);
	for (int i = 0; i < 4; i++) {
		const struct AtrPort* p = &a->input.port[i];
		// A paddle: 228 fully counter-clockwise, 1 fully clockwise
		int x = 114 - p->x * 113 / 32768, y = 114 - p->y * 113 / 32768;
		a->pokey.pot[i * 2] = (uint8_t) x;
		a->pokey.pot[i * 2 + 1] = (uint8_t) y;
	}
	bool brk = a->input.console & A8_BREAK;
	if (brk && !a->breakHeld) {
		pokeyBreak(&a->pokey);
	}
	a->breakHeld = brk;
	bool reset = a->input.console & A8_RESET;
	if (reset && !a->resetHeld) {
		if (a->xl) {
			// The XL/XE's Reset key resets the CPU
			a8CpuReset(a, &a->cpu);
		} else {
			// The 400/800's is an NMI the OS reads from NMIST
			a->antic.nmist = (a->antic.nmist & 0xC0) | 0x20;
			a->cpu.nmi = true;
		}
	}
	a->resetHeld = reset;
}

static void updateInput(struct A8* a) {
	if (a->computer) {
		updateInputComputer(a);
		return;
	}
	// Each stick's two pots: the count the scan stops at, about 6 at one end and 220 at the other
	for (int i = 0; i < 4; i++) {
		const struct AtrPort* p = &a->input.port[i];
		int x = 114 + p->x * 106 / 32768, y = 114 + p->y * 106 / 32768;
		if (p->buttons & A52_LEFT) {
			x = 6;
		} else if (p->buttons & A52_RIGHT) {
			x = 220;
		}
		if (p->buttons & A52_UP) {
			y = 6;
		} else if (p->buttons & A52_DOWN) {
			y = 220;
		}
		a->pokey.pot[i * 2] = x;
		a->pokey.pot[i * 2 + 1] = y;
	}
	bool down;
	uint8_t code = keyCode(a, &down);
	pokeyKey(&a->pokey, down, code);
	// The top fire button is the keyboard's shift line, and pressing it the break key's interrupt
	bool top = a->input.port[a->gtia.consol & 3].buttons & A52_FIRE_TOP;
	if (top && !a->pokey.shiftDown) {
		pokeyBreak(&a->pokey);
	}
	a->pokey.shiftDown = top;
}

static void power(struct A8* a) {
	static bool tables;
	if (!tables) {
		fourColourTable();
		tables = true;
	}
	memset(&a->cpu, 0, sizeof(a->cpu));
	memset(a->ram, 0, sizeof(a->ram));
	memset(&a->antic, 0, sizeof(a->antic));
	memset(&a->gtia, 0, sizeof(a->gtia));
	a->pfKeyed = false;
	a->pfBlank = false;
	memset(a->lineKept, 0, sizeof(a->lineKept));
	pokeyReset(&a->pokey);
	a->antic.nmist = 0x1F;
	a->cycle = 0;
	a->wsyncAt = 0;
	a->cpu.s = 0xFD;
	a->cpu.p = FLAG_I | FLAG_U;
	memset(&a->pia, 0, sizeof(a->pia));
	memset(&a->sio, 0, sizeof(a->sio));
	a->sio.nextByte = UINT64_MAX;
	a->speaker = false;
	a->cartBank = 0;
	a->cartOff = false;
	// The OS checks Option early in its start: held, the XL leaves BASIC off
	a->holdOption = a->computer && !a->basicOn ? 120 : 0;
	a->pokey.serialBaud = a->computer;
	a->xexAt = 0;
	a->xexPhase = a->xex ? A8_XEX_WAIT : A8_XEX_NONE;
	memset(&a->tapeState, 0, sizeof(a->tapeState));
	a->tapeState.next = UINT64_MAX;
	a->holdStart = a->tape && !a->typing ? 240 : 0;
	a->typed = 0;
	a->typeHeld = 0;
	a->typeWait = 0;
	pages(a);
	if (a->jit) {
		jitFlush(a->jit);
	}
	a8CpuReset(a, &a->cpu);
}

// How well a 16K image fits being two 8K chips (each showing twice) or one 16K chip: the number
// of its subroutine calls that land just after a return or a jump, where subroutines start
static int fit(const uint8_t* rom, bool two) {
	int found = 0;
	for (size_t i = 0; i + 2 < 0x4000; i++) {
		if (rom[i] != 0x20) {
			continue;
		}
		uint16_t target = rom[i + 1] | rom[i + 2] << 8;
		if (target < 0x4000 || target >= 0xC000) {
			continue;
		}
		uint32_t at = two ? (target < 0x8000 ? 0 : 0x2000) + (target & 0x1FFF) : target & 0x3FFF;
		if (at >= 3 && (rom[at - 1] == 0x60 || rom[at - 3] == 0x4C)) {
			found++;
		}
	}
	return found;
}

static bool nameHas(const char* name, const char* word) {
	if (!name) {
		return false;
	}
	for (const char* p = name; *p; p++) {
		size_t i = 0;
		while (word[i] && (p[i] | 0x20) == (word[i] | 0x20)) {
			i++;
		}
		if (!word[i]) {
			return true;
		}
	}
	return false;
}

// --- XEX programs: DOS's binary loader, run by the emulator once the OS hands over to DOS

// Where a call into the program returns to: an address no program runs (the stack page's foot)
enum { XEX_RETURN = 0x0100 };

static void xexCall(struct A8* a, uint16_t address) {
	// As JSR does: the return address less one goes on the stack
	uint16_t back = XEX_RETURN - 1;
	a->ram[0x100 + a->cpu.s--] = back >> 8;
	a->ram[0x100 + a->cpu.s--] = back & 0xFF;
	a->cpu.pc = address;
}

// Loads segments until one sets INITAD (and calls it) or the file ends (and runs it)
static void xexLoad(struct A8* a) {
	const uint8_t* f = a->xex;
	while (a->xexAt + 4 <= a->xexSize) {
		uint32_t at = a->xexAt;
		if (f[at] == 0xFF && f[at + 1] == 0xFF) {
			at += 2;
			if (at + 4 > a->xexSize) {
				break;
			}
		}
		uint16_t start = f[at] | f[at + 1] << 8, end = f[at + 2] | f[at + 3] << 8;
		at += 4;
		if (end < start) {
			break;
		}
		// INITAD is cleared before each segment, as DOS does, to see whether this one sets it
		a->ram[0x2E2] = a->ram[0x2E3] = 0;
		for (uint32_t i = 0; i <= (uint32_t) (end - start) && at < a->xexSize; i++, at++) {
			computerWrite(a, (uint16_t) (start + i), f[at]);
		}
		a->xexAt = at;
		uint16_t init = a->ram[0x2E2] | a->ram[0x2E3] << 8;
		if (init) {
			a->xexPhase = A8_XEX_INIT;
			xexCall(a, init);
			return;
		}
	}
	// The end of the file: the program runs from RUNAD, or if it set none, from its first segment
	a->xexPhase = A8_XEX_DONE;
	uint16_t run = a->ram[0x2E0] | a->ram[0x2E1] << 8;
	if (run) {
		xexCall(a, run);
	}
}

// Before each instruction while a program loads
static void xexStep(struct A8* a) {
	switch (a->xexPhase) {
	case A8_XEX_WAIT: {
		// The OS has started and goes to DOS (DOSVEC): the loader takes over there
		uint16_t dosvec = a->ram[0x0A] | a->ram[0x0B] << 8;
		if (dosvec && a->cpu.pc == dosvec) {
			a->ram[0x2E0] = a->ram[0x2E1] = 0;
			a->xexPhase = A8_XEX_LOAD;
			xexLoad(a);
		}
		break;
	}
	case A8_XEX_INIT:
		if (a->cpu.pc == XEX_RETURN) {
			// The init routine returned: on with the next segments
			xexLoad(a);
		}
		break;
	}
}

// A computer with a cartridge or a disk in drive 1
static void destroy(void* console);

// What is typed to load and run a tape saved from BASIC
static const char CLOAD[] = "CLOAD\n", RUN[] = "RUN\n";

// Whether a computer's game is played with paddles: its code reads both what the OS keeps of the first
// two paddles' positions (PADDL0-1) and of their triggers (PTRIG0-1), not far from each other. Only a
// file of one 16K cartridge or less (and its header) is looked through: a larger one may hold many
// programs, a disk's or a multi-game cartridge's, and one with paddles says nothing of the others. Some
// games use the later paddles' places as memory of their own.
static bool readsPaddles(const uint8_t* data, size_t size) {
	enum { PADDL0 = 0x70, PTRIG0 = 0x7C, NEAR = 0x1000, MOST = 0x4010 };
	size_t position = 0, trigger = 0;
	for (size_t i = 0; size <= MOST && i + 3 <= size; i++) {
		if (data[i + 2] != 2) {
			continue;
		}
		bool load = false, compare = false;
		switch (data[i]) {
		// LDA, LDX and LDY; LDA indexed by X and Y
		case 0xAD: case 0xAE: case 0xAC: case 0xBD: case 0xB9:
			load = true;
			break;
		// SBC and CMP, plain and indexed
		case 0xED: case 0xFD: case 0xF9: case 0xCD: case 0xDD: case 0xD9:
			compare = true;
			break;
		}
		// Kept as one more than where they are, 0 for none yet
		if ((load || compare) && (data[i + 1] & 0xFE) == PADDL0) {
			position = i + 1;
		} else if (load && (data[i + 1] & 0xFE) == PTRIG0) {
			trigger = i + 1;
		} else {
			continue;
		}
		if (position && trigger && (position > trigger ? position - trigger : trigger - position) <= NEAR) {
			return true;
		}
	}
	return false;
}

static enum AtrDevice computerDevice(void* console, int port) {
	return ((const struct A8*) console)->paddles ? ATR_PADDLES : ATR_JOYSTICK;
}

// AltirraOS, Avery Lee's replacement for the Atari's OS ROMs, for a system folder without one
static const uint8_t builtInXl[0x4000] = {
#include "altirraos-xl.inc"
};
static const uint8_t builtIn800[0x2800] = {
#include "altirraos-800.inc"
};
// Altirra BASIC, his replacement for Atari BASIC, likewise
static const uint8_t builtInBasic[0x2000] = {
#include "altirrabasic.inc"
};

static void* createComputer(const struct AtrGame* game, char* error, size_t errorSize) {
	const char* machine = game->option ? game->option("a8_machine") : NULL;
	bool old = machine && !strcmp(machine, "800");
	size_t osSize = old ? 0x2800 : 0x4000;
	if (game->bios && game->biosSize != osSize) {
		snprintf(error, errorSize, old ? "the Atari 800 needs its OS ROM (ATARIOSB.ROM, 10240 bytes)"
			: "the Atari XL/XE needs its OS ROM (ATARIXL.ROM, 16384 bytes)");
		return NULL;
	}
	struct A8* a = calloc(1, sizeof(*a));
	if (!a) {
		return NULL;
	}
	a->computer = true;
	a->xl = !old;
	a->xe = machine && !strcmp(machine, "xe");
	memcpy(a->os + (0x4000 - osSize), game->bios ? game->bios : old ? builtIn800 : builtInXl, osSize);
	a->pal = game->region == ATR_REGION_PAL || (game->region == ATR_REGION_AUTO && (nameHas(game->name, "(europe")
		|| nameHas(game->name, "(pal") || nameHas(game->name, "(germany") || nameHas(game->name, "(france")
		|| nameHas(game->name, "(uk")));
	a->lines = a->pal ? 312 : 262;
	const uint8_t* data = game->data;
	size_t size = game->size;
	if (size > A8_FILE_MOST) {
		snprintf(error, errorSize, "too large for an Atari 8-bit computer's cartridge, disk or tape (%zu bytes)", size);
		free(a);
		return NULL;
	}
	a->paddles = readsPaddles(data, size);
	bool tape = size >= 8 && !memcmp(data, "FUJI", 4);
	// A program file starts $FF $FF, but so can a bare cartridge image: one the
	// size of a cartridge is a program only when its name says so
	bool xex = !tape && size >= 6 && data[0] == 0xFF && data[1] == 0xFF
		&& (size % 0x2000 || nameHas(game->name, ".xex") || nameHas(game->name, ".com") || nameHas(game->name, ".exe"));
	bool disk = !xex && !tape && ((size >= 16 && data[0] == 0x96 && data[1] == 0x02) || (size >= 16 && !memcmp(data, "AT8X", 4))
		|| (size >= 16 && !memcmp(data, "SCP", 3))
		|| (size % 128 == 0 && size >= 92160 && size <= 0x200000 && !(size == 0x20000 || size == 0x40000)));
	if (tape) {
		a8TapeLoad(a, data, size);
		// A BASIC program saved to tape (CSAVE) rather than a boot tape: its first record starts
		// with BASIC's pointers, LOMEM 0 and VNTP $0100
		const uint8_t* first = NULL;
		for (size_t at = 0; at + 8 <= size; at += 8 + (data[at + 4] | data[at + 5] << 8)) {
			if (!memcmp(data + at, "data", 4)) {
				first = at + 15 <= size ? data + at + 8 : NULL;
				break;
			}
		}
		if (first && first[3] == 0 && first[4] == 0 && first[6] == 0x01) {
			// Saved with CSAVE: CLOAD reads its short gaps, then RUN once it is in
			a->typing = CLOAD;
			a->typingNext = RUN;
		}
	} else if (xex) {
		a->xex = malloc(size);
		memcpy(a->xex, data, size);
		a->xexSize = (uint32_t) size;
		if (game->disk && !a8DiskLoad(&a->disk[0], game->disk, game->diskSize, error, errorSize)) {
			free(a->xex);
			free(a);
			return NULL;
		}
	} else if (disk) {
		if (!a8DiskLoad(&a->disk[0], data, size, error, errorSize)) {
			free(a);
			return NULL;
		}
	} else {
		// A cartridge: a CAR file's header names its kind, a bare image is told by its size
		uint32_t type = 0;
		if (size >= 16 && !memcmp(data, "CART", 4)) {
			type = (uint32_t) data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7];
			data += 16;
			size -= 16;
		}
		a->rom = malloc(size ? size : 1);
		memcpy(a->rom, data, size);
		a->romSize = (uint32_t) size;
		a->cartKind = type == 1 ? A8_CART_8K : type == 2 ? A8_CART_16K
			: type == 12 || type == 13 || type == 14 || type == 23 || type == 24 || type == 25 ? A8_CART_XEGS
			: type == 33 || type == 34 || type == 35 || type == 36 || type == 37 || type == 38 ? A8_CART_XEGS_SWITCH
			: type == 54 || type == 55 || type == 56 ? A8_CART_SIC
			: a8CartDetect(data, size);
		// A board reads whole banks: 16K ones for the 16K board and SIC!, 8K ones for XEGS
		size_t least = a->cartKind == A8_CART_16K || a->cartKind == A8_CART_SIC ? 0x4000 : a->cartKind == A8_CART_8K ? 1 : 0x2000;
		if (a->cartKind == A8_CART_NONE || size < least) {
			snprintf(error, errorSize, "not a cartridge or disk image the Atari 8-bit computers take (%zu bytes)", size);
			free(a->rom);
			free(a);
			return NULL;
		}
	}
	// BASIC: on for a disk with a BASIC program saved on it, off for any other (some games on DOS
	// disks don't start with it in their memory) and for a cartridge, unless the option says
	memcpy(a->basic, game->bios2 && game->bios2Size == 0x2000 ? game->bios2 : builtInBasic, 0x2000);
	a->haveBasic = true;
	const char* basic = game->option ? game->option("a8_basic") : NULL;
	a->basicOn = basic ? !strcmp(basic, "on") : (disk && a8DiskHasBasic(&a->disk[0])) || a->typing;
	blipInit(&a->blip, a->pal ? 1773447.0 : 1789772.5, ATR_SAMPLE_RATE);
	makeColors(a);
	power(a);
	if (getenv("ATR_DEBUG")) {
		fprintf(stderr, "%s, %s, cartridge kind %d, disk %s, BASIC %s\n", a->xl ? (a->xe ? "130XE" : "800XL") : "800",
			a->pal ? "PAL" : "NTSC", a->cartKind, disk ? "in drive 1" : "none", a->basicOn ? "on" : "off");
	}
	// A blank disk in drive 2 for saves: the game's own disk is write-protected
	if (!a8SaveDisk(&a->disk[1])) {
		destroy(a);
		return NULL;
	}
	return a;
}

static void* create(const struct AtrGame* game, char* error, size_t errorSize) {
	struct A8* a = calloc(1, sizeof(*a));
	if (!a) {
		return NULL;
	}
	// Atari's BIOS if there is one, else arqATR's own (bios5200.s)
	static const uint8_t ownBios[0x800] = {
#include "bios5200.inc"
	};
	memcpy(a->bios, game->bios && game->biosSize >= 0x800 ? game->bios + game->biosSize - 0x800 : ownBios, 0x800);
	const uint8_t* data = game->data;
	size_t size = game->size;
	// A .car file's header names its board, which the size alone can't
	uint32_t type = 0;
	if (size > 16 && !memcmp(data, "CART", 4)) {
		type = (uint32_t) data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7];
		data += 16;
		size -= 16;
	}
	if (size > A8_FILE_MOST) {
		snprintf(error, errorSize, "too large for a 5200 cartridge (%zu bytes)", size);
		free(a);
		return NULL;
	}
	// Whole 4K pages, so a window over the image's end shows $FF past it
	size_t pages = (size + 0xFFF) & ~(size_t) 0xFFF;
	a->rom = malloc(pages < 0x4000 ? 0x4000 : pages);
	memset(a->rom, 0xFF, pages < 0x4000 ? 0x4000 : pages);
	memcpy(a->rom, data, size);
	a->romSize = (uint32_t) size;
	for (int i = 0; i < 8; i++) {
		a->map[i] = 0xFFFFFFFFu;
	}
	if (((type >= 71 && type <= 74) || (!type && size > 0xA000)) && size >= 0x10000 && size <= 0x80000 && !(size & (size - 1))) {
		a->cartKind = A8_CART_SUPER;
		mapSuper(a);
	} else if (size >= 0xA000) {
		// The 40K board: two banked 4K windows over 16K each, and 8K fixed
		// Dumps come in two orders: the fixed 8K last or first. The start address at $BFFE says which.
		a->board40k = true;
		uint16_t start = a->rom[0x9FFE] | a->rom[0x9FFF] << 8;
		a->base40k = start >= 0x8000 && start < 0xC000 ? 0 : 0x2000;
		uint32_t fixed = a->base40k ? 0 : 0x8000;
		a->map[0] = a->base40k;
		a->map[1] = a->base40k + 0x4000;
		a->map[4] = a->map[6] = fixed;
		a->map[5] = a->map[7] = fixed + 0x1000;
	} else if (size > 0x4000) {
		for (int i = 0; i < 8; i++) {
			a->map[i] = (uint32_t) (i * 0x1000) % (uint32_t) size;
		}
	} else if (size > 0x2000) {
		// 16K is either one chip, the same at $4000 and $8000, or two 8K chips each showing twice.
		// The code tells which: its subroutine calls only make sense one way.
		int one = fit(a->rom, false), both = fit(a->rom, true);
		bool two = type == 6 || (type != 16 && both > one);
		const char* chips = game->option ? game->option("a52_chips") : NULL;
		if (chips) {
			two = chips[0] == '2';
		}
		if (getenv("ATR_DEBUG")) {
			fprintf(stderr, "fits one chip %d, two %d\n", one, both);
		}
		for (int i = 0; i < 8; i++) {
			a->map[i] = two ? (uint32_t) ((i >> 2) * 0x2000 + (i & 1) * 0x1000) : (uint32_t) ((i & 3) * 0x1000);
		}
	} else {
		uint32_t mask = size > 0x1000 ? 0x1FFF : 0x0FFF;
		for (int i = 0; i < 8; i++) {
			a->map[i] = (uint32_t) (i * 0x1000) & mask;
		}
	}
	a->lines = 262;
	blipInit(&a->blip, 1789772.5, ATR_SAMPLE_RATE);
	makeColors(a);
	for (int i = 0; i < 4; i++) {
		a->pokey.pot[i * 2] = a->pokey.pot[i * 2 + 1] = 114;
	}
	power(a);
	return a;
}

static void destroy(void* console) {
	struct A8* a = console;
	if (getenv("ATR_DEBUG")) {
		fprintf(stderr, "size %X%s\n", a->romSize, a->cpu.jammed ? ", CPU jammed" : "");
	}
	free(a->rom);
	for (int i = 0; i < 4; i++) {
		a8DiskFree(&a->disk[i]);
	}
	a8DiskFree(&a->shelf);
	free(a->xex);
	free(a->tape);
	jitDestroy(a->jit);
	free(a);
}

static void reset(void* console, bool hard) {
	struct A8* a = console;
	if (hard) {
		power(a);
	} else {
		a8CpuReset(a, &a->cpu);
	}
}

static void run(void* console, const struct AtrInput* input) {
	struct A8* a = console;
	a->input = *input;
	updateInput(a);
	if (a->holdOption) {
		a->holdOption--;
	}
	if (a->holdStart) {
		a->holdStart--;
	}
	a->frameDone = false;
	a->pokey.fast = atrMode == ATR_FAST;
	if (atrMode == ATR_EXACT) {
		jitDestroy(a->jit);
		a->jit = NULL;
		a->jitMap = NULL;
	} else if (!a->jit) {
		jitStart(a);
	}
	static long trace = -1;
	if (trace < 0) {
		trace = getenv("ATR_TRACE") ? atol(getenv("ATR_TRACE")) : 0;
	}
	while (!a->frameDone) {
		if (trace > 0) {
			trace--;
			fprintf(stderr, "%04X a%02X x%02X y%02X s%02X p%02X line %d c%d\n", a->cpu.pc, a->cpu.a, a->cpu.x, a->cpu.y,
				a->cpu.s, a->cpu.p, a->antic.line, a->cycle);
		}
		if (a->xexPhase && a->xexPhase != A8_XEX_DONE) {
			jitSync(a);
			runOwed(a);
			xexStep(a);
		}
		if (atrMode == ATR_EXACT) {
			a8CpuStep(a, &a->cpu);
		} else if (a->jit) {
			if (!trace && (!a->xexPhase || a->xexPhase == A8_XEX_DONE) && jitRun(a->jit)) {
				continue;
			}
			jitStep(a);
		} else {
			a8BalancedCpuStep(a, &a->cpu);
			if (a->owed > a->owedFit) {
				runOwed(a);
				owedFit(a);
			}
		}
	}
	jitSync(a);
	blipEnd(&a->blip, (uint32_t) a->lines * LINE_CYCLES);
}

static void video(void* console, struct AtrVideo* v) {
	struct A8* a = console;
	// The middle 336 of the 384 pixels: what a television shows
	v->pixels = a->pixels + 24;
	v->width = 336;
	v->height = HEIGHT;
	v->pitch = WIDTH;
	v->aspect = 4.0 / 3.0;
}

static int audio(void* console, int16_t* samples, int max) {
	struct A8* a = console;
	return blipRead(&a->blip, samples, max);
}

static double fps(void* console) {
	const struct A8* a = console;
	return (a->pal ? 1773447.0 : 1789772.5) / LINE_CYCLES / a->lines;
}

enum { STATE_SIZE = offsetof(struct A8, jit) };

static size_t stateSize(void* console) {
	return STATE_SIZE;
}

static bool stateSave(void* console, uint8_t* data) {
	const struct A8* a = console;
	memcpy(data, a, STATE_SIZE);
	// Its pointers, which loading takes from the live console
	stateClear(data, offsetof(struct A8, rom), sizeof(a->rom), NULL, 0);
	stateClear(data, offsetof(struct A8, page), sizeof(a->page), NULL, 0);
	stateClear(data, offsetof(struct A8, tape), sizeof(a->tape), NULL, 0);
	stateClear(data, offsetof(struct A8, xex), sizeof(a->xex), NULL, 0);
	for (size_t i = 0; i < sizeof(a->disk) / sizeof(a->disk[0]); i++) {
		size_t const at = offsetof(struct A8, disk) + i * sizeof(a->disk[0]);
		stateClear(data, at + offsetof(struct A8Disk, image), sizeof(a->disk[i].image), NULL, 0);
	}
	// Of these it looks whether there is one
	uintptr_t const typing[2] = { a->typing != NULL, a->typingNext != NULL };
	memcpy(data + offsetof(struct A8, typing), &typing[0], sizeof(typing[0]));
	memcpy(data + offsetof(struct A8, typingNext), &typing[1], sizeof(typing[1]));
	return true;
}

// A state brought into the range this machine can be in, or false if it is for another machine or
// game. The other ROMs, the media and what was found in them are the live machine's; pointers are made
// again from them.
static bool loaded(struct A8* s, const struct A8* a) {
	STATE_BOOL(s->computer);
	STATE_BOOL(s->xl);
	STATE_BOOL(s->xe);
	STATE_BOOL(s->pal);
	STATE_BOOL(s->haveBasic);
	if (s->computer != a->computer || s->xl != a->xl || s->xe != a->xe || s->pal != a->pal || s->cartKind != a->cartKind) {
		return false;
	}
	// The CPU, its stack and the vectors in RAM point into the OS the state was made on
	if (s->computer && memcmp(s->os, a->os, sizeof(s->os))) {
		return false;
	}
	// Likewise BASIC, while it runs. A state from before one was built in may have none (haveBasic
	// false), and goes on without.
	if (s->computer && s->haveBasic && s->basicOn && memcmp(s->basic, a->basic, sizeof(s->basic))) {
		return false;
	}
	// The 5200's BIOS stays the state's: the CPU may be in it, and this console may have the other one
	memcpy(s->os, a->os, sizeof(s->os));
	memcpy(s->basic, a->basic, sizeof(s->basic));
	s->lines = a->lines;
	s->rom = a->rom;
	s->romSize = a->romSize;
	s->board40k = a->board40k;
	s->base40k = a->base40k;
	memcpy(s->disk, a->disk, sizeof(s->disk));
	s->tape = a->tape;
	s->tapeSize = a->tapeSize;
	s->xex = a->xex;
	s->xexSize = a->xexSize;
	// A 5200 window shows 4K of the image, which is kept in whole 4K pages, 16K at least
	uint32_t pages = (a->romSize + 0xFFFu) & ~0xFFFu;
	pages = pages < 0x4000 ? 0x4000 : pages;
	for (int i = 0; i < 8; i++) {
		if (!s->computer && s->map[i] != 0xFFFFFFFFu && (s->map[i] > pages - 0x1000 || !a->rom)) {
			return false;
		}
	}
	bool* const flags[] = { &s->basicOn, &s->resetHeld, &s->breakHeld, &s->cartOff, &s->pseudoE, &s->vblankBug,
		&s->freeStale, &s->dmaKept, &s->pfLatchStart, &s->pfLatchEnd, &s->pfActive, &s->pfFirst, &s->pfStray,
		&s->frameDone, &s->pfReady, &s->speaker, &s->pf.hiresLine, &s->antic.rowDli, &s->antic.vscrolling,
		&s->antic.waitVblank, &s->antic.rowStopVscroll, &s->pia.edgeA, &s->pia.edgeB, &s->sio.command,
		&s->tapeState.motor, &s->tapeState.started, &s->tapeState.dropped, &s->tapeState.coasting };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		STATE_BOOL(*flags[i]);
	}
	s->basicOn = s->basicOn && s->haveBasic;
	// The line's cycle, and the cycles that pass without a look from there, stay on the line
	STATE_WITHIN(s->cycle, 0, LINE_CYCLES - 1);
	STATE_WITHIN(s->calm, 0, LINE_CYCLES - 1 - s->cycle);
	STATE_WITHIN(s->owed, 0, 64);
	STATE_WITHIN(s->owedFit, 0, LINE_CYCLES);
	STATE_WITHIN(s->antic.line, 0, s->lines - 1);
	STATE_BELOW(s->antic.rowBytes, 49);
	for (int i = 0; i < 8; i++) {
		s->gtia.shiftState[i] &= 3;
	}
	STATE_WITHIN(s->spriteClock, 0, LINE_END_CLOCK);
	STATE_WITHIN(s->drawnClock, LEFT_CLOCK, LINE_END_CLOCK);
	STATE_WITHIN(s->pfStart, 0, 114);
	STATE_WITHIN(s->pfEnd, 0, 115);
	for (int c = 0; c < 116; c++) {
		if (s->pfSlot[c] >= 64) {
			s->pfSlot[c] = 0xFF;
		}
	}
	// The free cycles are worked out from the DMA map again when they don't follow from it
	struct A8* fresh = malloc(sizeof(*fresh));
	if (!fresh) {
		return false;
	}
	memcpy(fresh->dma, s->dma, sizeof(s->dma));
	// (entries past the last free cycle aren't written, so they start as the state has them: else every load
	// finds a difference and marks the table stale)
	memcpy(fresh->freeCycle, s->freeCycle, sizeof(s->freeCycle));
	freeCycles(fresh);
	if (memcmp(fresh->freeCycle, s->freeCycle, sizeof(s->freeCycle)) || memcmp(fresh->freeUpTo, s->freeUpTo, sizeof(s->freeUpTo))) {
		s->freeStale = true;
	}
	free(fresh);
	STATE_WITHIN(s->soundLevel, -(1 << 24), 1 << 24);
	STATE_WITHIN(s->holdStart, 0, 240);
	STATE_WITHIN(s->holdOption, 0, 1 << 16);
	// The serial bus: a command frame is five bytes, a reply or a sector's data at most 260, and
	// there are four drives
	struct A8Sio* sio = &s->sio;
	STATE_BELOW(sio->frameCount, 6);
	STATE_BELOW(sio->replyCount, 261);
	STATE_BELOW(sio->replySent, sio->replyCount + 1);
	STATE_BELOW(sio->expect, 261);
	if (sio->expect) {
		STATE_BELOW(sio->writeCount, sio->expect);
	}
	sio->drive &= 3;
	// The tape: a record under way lies in the file
	struct A8Tape* t = &s->tapeState;
	STATE_BELOW(t->at, s->tapeSize + 1);
	if (t->record && (t->record < 8 || t->record > s->tapeSize || t->recordLength > s->tapeSize - t->record)) {
		return false;
	}
	if (t->next != UINT64_MAX && (!s->tape || !t->record || t->byte >= t->recordLength)) {
		return false;
	}
	if (!t->bitCycles && t->record) {
		t->bitCycles = 1;
	}
	// The keys typed for a tape: CLOAD, then RUN
	if (!s->tape || !s->typing) {
		s->typing = s->typingNext = NULL;
	} else if (s->typingNext) {
		s->typing = CLOAD;
		s->typingNext = RUN;
	} else {
		s->typing = RUN;
	}
	if (s->typing) {
		STATE_BELOW(s->typed, strlen(s->typing) + 1);
	}
	STATE_BELOW(s->xexAt, s->xexSize + 1);
	if (!s->xex) {
		s->xexPhase = A8_XEX_NONE;
	}
	STATE_BELOW(s->xexPhase, A8_XEX_DONE + 1);
	m6502Loaded(&s->cpu);
	pokeyLoaded(&s->pokey);
	blipLoaded(&s->blip, a->blip.factor);
	return true;
}

static bool stateLoad(void* console, const uint8_t* data, size_t size) {
	struct A8* a = console;
	if (size != STATE_SIZE) {
		return false;
	}
	struct A8* s = malloc(sizeof(*s));
	if (!s) {
		return false;
	}
	memcpy(s, data, STATE_SIZE);
	bool ok = loaded(s, a);
	if (!ok && a->computer && s->xl == a->xl && memcmp(s->os, a->os, sizeof(s->os))) {
		a->notice = "arqATR: that state was made with another OS ROM";
	}
	if (ok) {
		if (a->jit) {
			jitReloading(a->jit, a->ram, s->ram, sizeof(a->ram));
			if (memcmp(a->bios, s->bios, sizeof(a->bios))) {
				jitFlush(a->jit);
			}
		}
		memcpy(a, s, STATE_SIZE);
	}
	free(s);
	if (!ok) {
		return false;
	}
	a->pfKeyed = false;
	a->pfBlank = false;
	memset(a->lineKept, 0, sizeof(a->lineKept));
	lateFetches(a);
	pages(a);
	if (a->jit) {
		jitMapAll(a);
	}
	a->done = a->ticks;
	return true;
}

// The game's disk (0) or the save disk (1) in drive 1, or neither (-1); the save disk is in drive 2
// unless it is in drive 1
static bool insertDisk(void* console, int which) {
	struct A8* a = console;
	struct A8Disk game = { 0 }, save = { 0 };
	struct A8Disk* places[3] = { &a->disk[0], &a->disk[1], &a->shelf };
	for (int i = 0; i < 3; i++) {
		if (places[i]->image) {
			*(places[i]->save ? &save : &game) = *places[i];
		}
		memset(places[i], 0, sizeof(*places[i]));
	}
	if (which == 1) {
		a->disk[0] = save;
		a->shelf = game;
	} else {
		a->disk[1] = save;
		*(which == 0 ? &a->disk[0] : &a->shelf) = game;
	}
	return game.image != NULL;
}

static bool loadDisk(void* console, const uint8_t* data, size_t size) {
	struct A8* a = console;
	struct A8Disk* place = a->disk[0].image && !a->disk[0].save ? &a->disk[0]
		: a->disk[1].image && !a->disk[1].save ? &a->disk[1] : &a->shelf;
	struct A8Disk* image = malloc(sizeof(*image));
	char error[64];
	bool const ok = image && a8DiskLoad(image, data, size, error, sizeof(error));
	if (ok) {
		a8DiskFree(place);
		*place = *image;
	} else if (image) {
		a8DiskFree(image);
	}
	free(image);
	return ok;
}

static const char* notice(void* console) {
	struct A8* a = console;
	const char* text = a->notice;
	a->notice = NULL;
	return text;
}

static uint8_t* memory(void* console, enum AtrMemory which, size_t* size) {
	struct A8* a = console;
	if (which == ATR_MEMORY_SAVE && a->computer) {
		struct A8Disk* places[3] = { &a->disk[0], &a->disk[1], &a->shelf };
		for (int i = 0; i < 3; i++) {
			if (places[i]->save) {
				*size = places[i]->size;
				return places[i]->image;
			}
		}
		return NULL;
	}
	if (which != ATR_MEMORY_RAM) {
		return NULL;
	}
	*size = a->computer ? (a->xe ? 0x20000 : 0x10000) : 0x4000;
	return a->ram;
}

const struct AtrCore a52Core = {
	.system = ATR_5200, .name = "Atari 5200", .create = create, .destroy = destroy, .reset = reset, .run = run,
	.video = video, .audio = audio, .fps = fps, .stateSize = stateSize, .stateSave = stateSave,
	.stateLoad = stateLoad, .memory = memory,
};

const struct AtrCore a8Core = {
	.system = ATR_800, .name = "Atari 8-bit computer", .create = createComputer, .destroy = destroy,
	.reset = reset, .run = run, .video = video, .audio = audio, .fps = fps, .stateSize = stateSize,
	.stateSave = stateSave, .stateLoad = stateLoad, .memory = memory, .device = computerDevice, .insertDisk = insertDisk,
	.loadDisk = loadDisk,
	.notice = notice,
};
