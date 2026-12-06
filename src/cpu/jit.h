/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_JIT_H
#define ARQ_ATR_JIT_H

#include "cpu/m6502.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The 6502 recompiler, for Balanced and Fast: a console's code compiled to the host's a block at a
// time, giving the same results as the interpreter (m6502.inc), which Exact keeps. Compiled code
// stops for whatever the console has due, and runs on the interpreter what it doesn't compile.

struct JitConsole {
	void* console;
	struct M6502* cpu;
	uint64_t* ticks;
	// Reads and writes below ramTop are the RAM's, with nothing else to them; code is compiled only
	// from there.
	uint8_t* ram;
	uint32_t ramTop;
	// 0 for the NMOS chip, 1 for the 65SC02 (M6502_CMOS)
	int cmos;
	// What a bus access costs on the console's clock. An instruction byte fetched straight after
	// another costs saving less, unless its address has none of mask's bits set (the Lynx's page
	// mode: open says whether the last access was a fetch).
	int accessTicks, saving, mask;
	bool* open;
	// Runs one instruction on the interpreter, nothing after it.
	void (*step)(void* console);
	// Runs whatever has fallen due by the clock now and returns when compiled code must next look;
	// sets *leave when it must stop instead (the frame is over, or an interrupt is wanted).
	uint64_t (*due)(void* console, bool* leave);
	// A data access at or above ramTop, with its ticks counted as the console's bus counts them
	// (NULL: such an instruction runs on the interpreter)
	uint8_t (*read)(void* console, uint16_t address);
	void (*write)(void* console, uint16_t address, uint8_t value);
};

struct Jit;

struct Jit* jitCreate(const struct JitConsole* console);
void jitDestroy(struct Jit* jit);
// Runs compiled code from the CPU's pc until it has to stop. Returns false, having run nothing, when
// the next instruction is the interpreter's.
bool jitRun(struct Jit* jit);
// The console wrote to memory compiled code came from (jitCodeMap is nonzero there), other than
// through compiled code: the interpreter, or a coprocessor.
void jitWritten(struct Jit* jit, uint32_t address, uint32_t size);
const uint8_t* jitCodeMap(const struct Jit* jit);
// Throws away every compiled block, after a state is loaded.
void jitFlush(struct Jit* jit);
// The console's RAM top or fetch saving changed; compiled code made for the old ones is thrown away.
void jitMemory(struct Jit* jit, uint32_t ramTop, int saving);

#endif
