/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_JIT_INTERNAL_H
#define ARQ_ATR_JIT_INTERNAL_H

#include "cpu/jit.h"

// The recompiler's own structures (blocks, links, the lookup table) and what jit.c and the backends
// share.

enum {
	MAX_BLOCK_INSTS = 48,
	CODE_SIZE = 8 << 20,
	// A block may need this much room; with less left, the code memory is emptied first.
	BLOCK_ROOM = 64 << 10,
	// Instructions run on the interpreter in a row inside a compiled block (after an interrupt)
	// before a block is compiled from the middle of it anyway
	MID_STEPS = 32,
	// Writes to a byte compiled code came from before an operand there is read as it runs
	SMC_LIMIT = 2,
};

// What an instruction does, for the backends; the rest runs on the interpreter (K_STEP, and
// K_STEP_JUMP for those that go somewhere compiled code can't know).
enum Kind {
	K_STEP,
	K_STEP_JUMP,
	K_LOAD,
	K_STORE,
	K_ORA,
	K_AND,
	K_EOR,
	K_ADC,
	K_SBC,
	K_CMP,
	K_BIT,
	K_ASL,
	K_LSR,
	K_ROL,
	K_ROR,
	K_INC,
	K_DEC,
	K_TRANSFER,
	K_CLC,
	K_SEC,
	K_CLV,
	K_CLD,
	K_SED,
	K_PUSH,
	K_PULL,
	K_PHP,
	K_BRANCH,
	K_JMP,
	K_JSR,
	K_RTS,
	K_NOP,
};

// Where the operand is
enum Mode {
	M_IMP,
	M_ACC,
	M_IMM,
	M_ZP,
	M_ZPX,
	M_ZPY,
	M_ABS,
	M_ABX,
	M_ABY,
	M_IZX,
	M_IZY,
	M_IZP,
	M_REL,
};

// The registers an instruction names: R_ZERO is STZ's zero
enum {
	R_A,
	R_X,
	R_Y,
	R_S,
	R_ZERO,
};

// A branch's condition: the flag and whether it must be set
enum {
	C_N,
	C_V,
	C_C,
	C_Z,
	C_ALWAYS,
};

struct Inst {
	uint16_t pc;
	uint8_t opcode, len, kind, mode;
	// The register loaded, stored, pushed, pulled, compared or counted; a transfer's source
	uint8_t reg, dst;
	// The branch condition, and the value the flag must have
	uint8_t cond;
	bool when;
	// Imm, zp or absolute operand; a branch's or jump's target
	uint16_t operand;
	// Ticks as compiled (the plain way, the fetch saving known from the instruction before), more
	// when an index carries into the next page, and a branch's when it is taken
	int cost, crossCost, takenCost;
	// Whether the last access was an instruction fetch (JitConsole.saving), and a taken branch's
	bool openOut, takenOpenOut;
	// Its memory access may be at or above ramTop (an I/O register): it then runs on the interpreter,
	// unless that access is its last and nothing else it does can be up there (io), when the
	// console's read or write is called for it
	bool mayIo, io;
	// Its operand is read from memory as it runs, as the game keeps rewriting it
	bool var;
	// Its data is at a fixed address in a chunk that may be mapped elsewhere: found as it runs
	bool banked;
	// The most ticks it can take (a branch taken, an index carried, a slow I/O access)
	int maxCost;
	// The bus's value before an I/O read: the operand's last byte
	uint8_t busBefore;
};

struct Block;

struct Link {
	// The jump to patch, and where it goes when the link is undone
	uint8_t* site;
	uint8_t* stub;
	uint16_t target;
	struct Block* from;
	struct Block* to;
	// The others linked into the same block
	struct Link* nextIn;
};

struct Block {
	// The 6502 bytes it was compiled from: [pc, end)
	uint32_t pc, end;
	bool valid;
	void* entry;
	struct Link* links;
	int linkCount;
	struct Link* incoming;
	// Blocks starting in the same 256-byte page
	struct Block* nextInPage;
	// Bytes in it compiled code doesn't depend on (operands read as it runs), by offset
	uint8_t loose[(MAX_BLOCK_INSTS * 3 + 7) / 8];
	// The map of its first and last chunk when it was compiled; put aside (not in pages) while one
	// of them shows something else, unless it is checked: then it stays, and its code checks the map
	// as it is entered
	uintptr_t mapFirst, mapLast;
	bool rom, parked, checked;
};

enum { LAST_NONE = 0x10000 };

enum {
	CHUNK_CODE = 1,
	// Mapped elsewhere since compiling began: data there is found as compiled code runs
	CHUNK_BANKED = 2,
};

enum ExitReason {
	// Stopped: what the console has due, or an interrupt, needs the interpreter's loop
	EXIT_LEAVE,
	// A jump's target (exitPc) has no compiled code yet
	EXIT_LOOKUP,
	// A direct jump not linked yet (exitLink)
	EXIT_LINK,
};

struct Jit {
	// What compiled code reads and writes (kept first, so their offsets are small)
	uint64_t deadline;
	// The backend's ticks past the deadline at an instruction's start, after an I/O access
	int64_t ioT;
	void* sp;
	struct M6502* cpu;
	uint64_t* ticks;
	uint8_t* ram;
	uint8_t* codeMap;
	// Writes to each byte compiled code came from
	uint8_t* smc;
	void** lookup;
	bool* open;
	uint32_t exitPc;
	struct Link* exitLink;
	// Set by a helper when compiled code must stop at the end of the instruction
	uint8_t leave;
	// With an open bus (JitConsole.bus): the last instruction compiled code ran whose bus value the
	// console hasn't been given, or LAST_NONE
	uint32_t lastPc;
	// N and Z in the backends' form (see jit-compile.h) to and from P's bits
	uint8_t pOfNz[512];
	uint16_t nzOfP[256];
	// By chunk, what is added to an address to give the host's address of the byte (0: the console's
	// read or write)
	uintptr_t rmap[JIT_CHUNKS], wmap[JIT_CHUNKS];

	struct JitConsole io;
	// The console maps its memory by chunk (jitMapChunk) rather than giving a RAM top; a block was
	// compiled that checks the map
	bool mapped, compiledEver, checking;
	// From zpLow and stackLow up, the zero page and the stack are plain memory in one piece: host
	// address zpHost + address, stackHost + address
	uint32_t zpLow, stackLow;
	uintptr_t zpHost, stackHost;
	uint8_t* code;
	uint8_t* codeStart;
	uint8_t* codeEnd;
	uint8_t* codeNext;
	// Shared routines the backend emitted
	void* missRoutine;
	struct Block* pages[256];
	// Blocks thrown away, kept until the code memory is emptied
	struct Block* dead;
	int midSteps;
	// Blocks parked by page, and the chunks' flags
	struct Block* parkedPages[256];
	uint8_t chunkFlags[JIT_CHUNKS];
	// Chunks a block that doesn't check the map may have been compiled from
	bool plain[JIT_CHUNKS];
	// The RAM top and fetch saving the code was compiled for, and the instructions the interpreter
	// has run since they changed
	uint32_t codeRamTop, foreignSteps;
	int codeSaving;
	uint64_t compiles, flushes, invalidations, steps, enters;
};

enum { FOREIGN_STEPS = 256 };

// The backend's part
bool backendInit(struct Jit* jit);
// Emits a block's code at jit->codeNext; false when it didn't fit.
bool backendCompile(struct Jit* jit, struct Block* block, const struct Inst* insts, int count);
// Points a link's jump somewhere else.
void backendPatch(uint8_t* site, const void* target);
int backendEnter(struct Jit* jit, void* entry);

// Called from the shared routines
bool jitHelperDue(struct Jit* jit);
bool jitHelperStep(struct Jit* jit, uint32_t packed);
bool jitHelperWrite(struct Jit* jit, uint32_t packed, struct Block* block);
// An instruction's last access, at or above ramTop: before is its ticks up to there, t the backend's
// ticks past the deadline. They leave the deadline at the instruction's start, so that the console
// is looked at when it ends, unless the console's ioDue says it needn't be (ioT then has the ticks).
// The read's address has the bus's value before it in bits 16-23; the write's packed has the
// address, the byte in bits 16-23 and the bus's value before it in 24-31.
uint32_t jitHelperIoRead(struct Jit* jit, uint32_t address, uint32_t before, int64_t t);
void jitHelperIoWrite(struct Jit* jit, uint32_t packed, uint32_t before, int64_t t);

#endif
