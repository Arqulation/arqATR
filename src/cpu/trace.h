/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_TRACE_H
#define ARQ_ATR_TRACE_H

#include "cpu/m6502.h"

enum { TRACE_MAX = 16 };

// One instruction's bus accesses: its bytes are read from bytes, every other read gives data.
// A fetch is a read of the byte before the pc, as the Lynx's page mode sees it.
struct Trace {
	struct M6502 cpu;
	const uint8_t* bytes;
	uint8_t data;
	uint16_t at;
	int count;
	uint16_t address[TRACE_MAX];
	bool fetch[TRACE_MAX];
	bool write[TRACE_MAX];
};

// Runs the instruction at t->cpu.pc on the NMOS chip, or the 65SC02 when cmos is set.
void traceRun(struct Trace* t, int cmos);

#endif
