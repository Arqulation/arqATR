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
	// from there. A console that maps its memory (jitMapChunk) leaves them unused.
	uint8_t* ram;
	uint32_t ramTop;
	// 0 for the NMOS chip, 1 for the 65SC02 (M6502_CMOS)
	int cmos;
	// What a bus access costs on the console's clock. An instruction byte fetched straight after
	// another costs saving less, unless its address has none of mask's bits set (the Lynx's page
	// mode: open says whether the last access was a fetch).
	int accessTicks, saving, mask;
	bool* open;
	// What more an I/O access may take on top of accessTicks
	int ioExtra;
	// Things the console has due happen inside instructions (a coprocessor's DMA, an interrupt):
	// an instruction that would run to the deadline runs on the interpreter instead.
	bool stepAtDeadline;
	// The data bus's last value, which reads of some I/O registers show (NULL: none do). Only an
	// I/O read whose last access before is the instruction's own operand is the console's read then.
	uint8_t* bus;
	// Runs one instruction on the interpreter, nothing after it.
	void (*step)(void* console);
	// Runs whatever has fallen due by the clock now and returns when compiled code must next look;
	// sets *leave when it must stop instead (the frame is over, or an interrupt is wanted).
	uint64_t (*due)(void* console, bool* leave);
	// A data access at or above ramTop, with its ticks counted as the console's bus counts them
	// (NULL: such an instruction runs on the interpreter)
	uint8_t (*read)(void* console, uint16_t address);
	void (*write)(void* console, uint16_t address, uint8_t value);
	// After such an access, when compiled code must next look, if nothing need be looked at when
	// the instruction ends (NULL or 0: look then)
	uint64_t (*ioDue)(void* console);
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
// The console wrote, its own way, the byte at host that address shows or has shown, which compiled
// code reads straight from but doesn't write (a board's RAM behind a read-only map): blocks compiled
// from it go, parked ones too.
void jitForget(struct Jit* jit, uint16_t address, const uint8_t* host);
// Throws away every compiled block.
void jitFlush(struct Jit* jit);
// Before a state is loaded: the console's memory at now (size bytes) is about to hold what is at
// incoming. Blocks compiled from bytes that change go; the rest are kept. The console maps its
// memory again afterwards (and calls jitMemory) as for any other change.
void jitReloading(struct Jit* jit, const uint8_t* now, const uint8_t* incoming, size_t size);
// Where accesses to a 64-byte chunk of the address space go (chunk = address >> 6): reads to read,
// writes to write (pointers to the chunk's first byte; NULL: the console's read or write), and
// whether code may be compiled from it. A chunk written directly must be read from the same place.
// Blocks compiled from a chunk that only reads (ROM) are kept for when it shows the same again.
// Compiled code running stops at the end of the instruction when the map changed.
enum { JIT_CHUNK_SHIFT = 6, JIT_CHUNKS = 0x10000 >> JIT_CHUNK_SHIFT };
void jitMapChunk(struct Jit* jit, unsigned chunk, const uint8_t* read, uint8_t* write, bool code);
// The console's RAM top or fetch saving changed; compiled code made for the old ones is thrown away.
void jitMemory(struct Jit* jit, uint32_t ramTop, int saving);

#endif
