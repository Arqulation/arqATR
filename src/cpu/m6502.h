/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_M6502_H
#define ARQ_ATR_M6502_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// The 6502 every Atari here has: the 2600's 6507, the 5200's and 7800's Sally (6502C) and the
// Lynx's 65SC02. The instruction code is in m6502.inc, which each console includes with its own
// bus, so a bus access is inlined into every cycle.

enum {
	FLAG_C = 1, FLAG_Z = 2, FLAG_I = 4, FLAG_D = 8, FLAG_B = 16, FLAG_U = 32, FLAG_V = 64, FLAG_N = 128
};

struct M6502 {
	uint16_t pc;
	uint8_t a, x, y, s, p;
	// The IRQ line as a set of sources (low while any is set), and an NMI edge not yet taken
	uint8_t irq;
	bool nmi;
	// Whether an interrupt was wanted at the end of the last cycle and of the one before: an
	// instruction is followed by the interrupt its second-to-last cycle saw
	bool intNow, intPrev;
	// An NMOS chip stopped by one of its twelve jam opcodes, until reset
	bool jammed;
	// Set by the bus when RDY or HALT held the cycle being run: the NMOS chip's SHA, SHX, SHY and
	// TAS then store without the address's high byte mixed in. Cleared by each of those opcodes.
	bool held;
	// 65SC02: stopped by WAI until an interrupt (not used by the Lynx's CPU, which has no WAI)
	bool waiting;
};

// A CPU from a save state: its flags made true or false
static inline void m6502Loaded(struct M6502* c) {
	bool* const flags[] = { &c->nmi, &c->intNow, &c->intPrev, &c->jammed, &c->held, &c->waiting };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		uint8_t byte;
		memcpy(&byte, flags[i], 1);
		*flags[i] = byte != 0;
	}
}

#endif
