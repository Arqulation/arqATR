/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cpu/jit-compile.h"
#include "a64/emit.h"

#include <stddef.h>
#include <stdlib.h>

// Register use in generated code:
//   x19  struct Jit       x20  the RAM      x21  the code map (nonzero where code was compiled from)
//   x22  ticks - deadline: negative until the console has something due
//   w23 w24 w25 w26  A X Y S       w27  N and Z (jit-compile.h)
//   w28  P's other bits, where P has them: C, V, I, D, B and U
//   w0-w4 x16  scratch: an address is in w1, a byte read or worked out in w0. The shared routines
//   are called with bl (x30 is free in compiled code) and take a pc and whether the fetch saving is
//   counted (bit 16) in w1.

#define JIT(field) ((unsigned) offsetof(struct Jit, field))
#define CPU(field) ((unsigned) offsetof(struct M6502, field))

enum {
	X_JIT = 19,
	X_RAM = 20,
	X_MAP = 21,
	X_T = 22,
	W_NZ = 27,
	W_P = 28,
	TMP = 16,
};

static const int guestReg[4] = { 23, 24, 25, 26 };

static struct {
	uint8_t* enter;
	uint8_t* leaveStored;
	uint8_t* link;
	uint8_t* due;
	uint8_t* step;
	uint8_t* write;
	uint8_t* ioRead;
	uint8_t* ioWrite;
} routine;

static void flush(const uint8_t* start, const uint8_t* end) {
	__builtin___clear_cache((char*) start, (char*) end);
}

void backendPatch(uint8_t* site, const void* target) {
	patchBranch(site, target);
	flush(site, site + 4);
}

// Calls a C function anywhere in the address space.
static void callAbs(struct Emitter* e, const void* fn) {
	aMovImm64(e, TMP, (uint64_t) (uintptr_t) fn);
	aBlr(e, TMP);
}

// A bool a C function returned is its low byte
static uint8_t* ifTrue(struct Emitter* e, const void* target) {
	aAndBits(e, 0, 0, 0, 8);
	return aCbnz(e, 0, target);
}

// The guest's registers and flags into the CPU, and back. They use w2 to w4.
static void storeGuest(struct Emitter* e) {
	aLdrX(e, 2, X_JIT, JIT(cpu));
	aStrb(e, guestReg[R_A], 2, CPU(a));
	aStrb(e, guestReg[R_X], 2, CPU(x));
	aStrb(e, guestReg[R_Y], 2, CPU(y));
	aStrb(e, guestReg[R_S], 2, CPU(s));
	aAddImmX(e, 3, X_JIT, JIT(pOfNz));
	aLdst(e, L_LDRB, 3, 3, W_NZ, L_UXTW);
	aDp(e, A_ORR, 3, 3, W_P, S_LSL, 0);
	aStrb(e, 3, 2, CPU(p));
}

static void loadGuest(struct Emitter* e) {
	aLdrX(e, 2, X_JIT, JIT(cpu));
	aLdrb(e, guestReg[R_A], 2, CPU(a));
	aLdrb(e, guestReg[R_X], 2, CPU(x));
	aLdrb(e, guestReg[R_Y], 2, CPU(y));
	aLdrb(e, guestReg[R_S], 2, CPU(s));
	aLdrb(e, 3, 2, CPU(p));
	aAddImmX(e, 4, X_JIT, JIT(nzOfP));
	aLdst(e, L_LDRH, W_NZ, 4, 3, L_UXTW | 0x1000);
	aLogicImm(e, A_AND_IMM, W_P, 3, 0x7F);
	aLogicImm(e, A_AND_IMM, W_P, W_P, ~(uint32_t) FLAG_Z);
}

// The clock from x22, and x22 from the clock
static void storeTicks(struct Emitter* e) {
	aLdrX(e, 2, X_JIT, JIT(deadline));
	aDp(e, A_ADD | W64, 2, 2, X_T, S_LSL, 0);
	aLdrX(e, 3, X_JIT, JIT(ticks));
	aStrX(e, 2, 3, 0);
}

static void loadTicks(struct Emitter* e) {
	aLdrX(e, 2, X_JIT, JIT(ticks));
	aLdrX(e, X_T, 2, 0);
	aLdrX(e, 2, X_JIT, JIT(deadline));
	aDp(e, A_SUB | W64, X_T, X_T, 2, S_LSL, 0);
}

// Everything to the console, the pc and fetch saving from w1
static void storeAll(struct Emitter* e) {
	storeGuest(e);
	storeTicks(e);
	aLdrX(e, 2, X_JIT, JIT(cpu));
	aStrh(e, 1, 2, CPU(pc));
	aLsrImm(e, 3, 1, 16);
	aLdrX(e, 2, X_JIT, JIT(open));
	aStrb(e, 3, 2, 0);
	aAndBits(e, 3, 1, 0, 16);
	aStr(e, 3, X_JIT, JIT(exitPc));
}

// Back to backendEnter's caller with the reason in w0
static void restoreHost(struct Emitter* e, int reason) {
	aLdrX(e, 2, X_JIT, JIT(sp));
	aMovX(e, SP, 2);
	aMovImm(e, 0, (uint32_t) reason);
	aLdp(e, 19, 20, 16);
	aLdp(e, 21, 22, 32);
	aLdp(e, 23, 24, 48);
	aLdp(e, 25, 26, 64);
	aLdp(e, 27, 28, 80);
	aPop(e, 29, 30, 96);
	aRet(e);
}

bool backendInit(struct Jit* jit) {
	struct Emitter e = { jit->codeNext, jit->codeNext, jit->codeEnd };

	// int enter(struct Jit* jit, void* entry)
	routine.enter = e.p;
	aPush(&e, 29, 30, 96);
	aStp(&e, 19, 20, 16);
	aStp(&e, 21, 22, 32);
	aStp(&e, 23, 24, 48);
	aStp(&e, 25, 26, 64);
	aStp(&e, 27, 28, 80);
	aMovX(&e, X_JIT, 0);
	aMovX(&e, TMP, 1);
	aMovX(&e, 2, SP);
	aStrX(&e, 2, X_JIT, JIT(sp));
	aLdrX(&e, X_RAM, X_JIT, JIT(ram));
	aLdrX(&e, X_MAP, X_JIT, JIT(codeMap));
	loadTicks(&e);
	loadGuest(&e);
	aBr(&e, TMP);

	// Leaving with everything stored already
	routine.leaveStored = e.p;
	restoreHost(&e, EXIT_LEAVE);

	// A jump to a pc (w1) with no code: the lookup table's empty entries
	jit->missRoutine = e.p;
	storeAll(&e);
	restoreHost(&e, EXIT_LOOKUP);

	// A direct jump not linked yet: its target in w1, the link in x2
	routine.link = e.p;
	aStrX(&e, 2, X_JIT, JIT(exitLink));
	storeAll(&e);
	restoreHost(&e, EXIT_LINK);

	// Called when x22 reaches 0, with the next pc in w1: the console runs what is due. The guest's
	// registers are the host's saved ones, so only the ticks come back.
	routine.due = e.p;
	aPush(&e, 29, 30, 16);
	storeAll(&e);
	aMovX(&e, 0, X_JIT);
	callAbs(&e, (const void*) jitHelperDue);
	ifTrue(&e, routine.leaveStored);
	loadTicks(&e);
	aPop(&e, 29, 30, 16);
	aRet(&e);

	// An instruction on the interpreter: w1 as jitHelperStep's packed
	routine.step = e.p;
	aPush(&e, 29, 30, 16);
	storeGuest(&e);
	storeTicks(&e);
	aMovX(&e, 0, X_JIT);
	callAbs(&e, (const void*) jitHelperStep);
	ifTrue(&e, routine.leaveStored);
	loadTicks(&e);
	loadGuest(&e);
	aPop(&e, 29, 30, 16);
	aRet(&e);

	// A write into compiled code: the address in w1, the byte in w2, the block running in x3
	routine.write = e.p;
	aPush(&e, 29, 30, 16);
	aDp(&e, A_ORR, 1, 1, 2, S_LSL, 16);
	aMovX(&e, 0, X_JIT);
	aMovX(&e, 2, 3);
	callAbs(&e, (const void*) jitHelperWrite);
	aAndBits(&e, 0, 0, 0, 8);
	uint8_t* kept = aCbz(&e, 0, NULL);
	// The block was written: it stops at the end of this instruction
	aLdrX(&e, 2, X_JIT, JIT(deadline));
	aDp(&e, A_ADD | W64, 2, 2, X_T, S_LSL, 0);
	aStrX(&e, 2, X_JIT, JIT(deadline));
	aMovImm(&e, X_T, 0);
	patchHere(&e, kept);
	aPop(&e, 29, 30, 16);
	aRet(&e);

	// An instruction's last access, outside the RAM: the address in w1, its ticks before it in w0;
	// the byte read comes back in w0, the byte to write is in w2. They leave the ticks so that the
	// console is looked at after the instruction.
	routine.ioRead = e.p;
	aPush(&e, 29, 30, 16);
	aMov(&e, 2, 0);
	aMovX(&e, 0, X_JIT);
	aMovX(&e, 3, X_T);
	callAbs(&e, (const void*) jitHelperIoRead);
	aAndBits(&e, 0, 0, 0, 8);
	aMovImm(&e, X_T, 0);
	aPop(&e, 29, 30, 16);
	aRet(&e);

	routine.ioWrite = e.p;
	aPush(&e, 29, 30, 16);
	aAndBits(&e, 1, 1, 0, 16);
	aDp(&e, A_ORR, 1, 1, 2, S_LSL, 16);
	aMov(&e, 2, 0);
	aMovX(&e, 0, X_JIT);
	aMovX(&e, 3, X_T);
	callAbs(&e, (const void*) jitHelperIoWrite);
	aMovImm(&e, X_T, 0);
	aPop(&e, 29, 30, 16);
	aRet(&e);

	if (e.p > e.end) {
		return false;
	}
	flush(jit->codeNext, e.p);
	jit->codeNext = e.p;
	return true;
}

int backendEnter(struct Jit* jit, void* entry) {
	return ((int (*)(struct Jit*, void*)) (void*) routine.enter)(jit, entry);
}

// --- Compiling a block

enum ColdKind {
	COLD_STEP,
	COLD_DUE,
	COLD_WRITE,
	COLD_TAKEN,
	COLD_IO_READ,
	COLD_IO_WRITE,
};

struct Cold {
	int kind;
	// The branch here from the body, and where to go back to
	uint8_t* from;
	uint8_t* back;
	int nz;
	uint32_t packed;
	int value;
	const struct Inst* in;
};

struct Compiler {
	struct Jit* jit;
	struct Block* block;
	struct Emitter e;
	// Where N and Z come from: a register holding a byte, or w27 in jit-compile.h's form
	int nz;
	struct Cold cold[MAX_BLOCK_INSTS * 4];
	int coldCount;
};

static struct Cold* addCold(struct Compiler* c, int kind, uint8_t* from) {
	struct Cold* k = &c->cold[c->coldCount++];
	*k = (struct Cold) { .kind = kind, .from = from, .nz = c->nz };
	return k;
}

static void nzToW27(struct Emitter* e, int nz) {
	if (nz != W_NZ) {
		aMov(e, W_NZ, nz);
	}
}

// A jump to the pc in w1, through the lookup table
static void dispatch(struct Emitter* e) {
	aLdrX(e, TMP, X_JIT, JIT(lookup));
	aLdst(e, L_LDRX, TMP, TMP, 1, L_UXTW | 0x1000);
	aBr(e, TMP);
}

// A byte or 16 bits of the RAM at a fixed address
static void ramLoad(struct Emitter* e, uint32_t op, int rt, uint32_t address) {
	if (op == L_LDRB && address < 0x1000) {
		aLdrb(e, rt, X_RAM, address);
	} else if (op == L_LDRH && address < 0x2000 && !(address & 1)) {
		aLdrh(e, rt, X_RAM, address);
	} else {
		aMovImm(e, TMP, address);
		aLdst(e, op, rt, X_RAM, TMP, L_UXTW);
	}
}

// A logic operation with a constant, any constant
static void logicImm(struct Emitter* e, uint32_t immOp, uint32_t op, int rd, int rn, uint32_t value) {
	if (!aLogicImm(e, immOp, rd, rn, value)) {
		aMovImm(e, TMP, value);
		aDp(e, op, rd, rn, TMP, S_LSL, 0);
	}
}

static void byte(struct Emitter* e, int reg) {
	aAndBits(e, reg, reg, 0, 8);
}

// x22 past the instruction's ticks
static void ticksAdd(struct Emitter* e, int rd, int ticks) {
	if (ticks < 0) {
		aDpImm(e, A_SUB_IMM | W64, rd, X_T, (unsigned) -ticks);
	} else {
		aDpImm(e, A_ADD_IMM | W64, rd, X_T, (unsigned) ticks);
	}
}

// A direct jump to target that can be linked, after ticks the fetch saving gives back
static void linkExit(struct Compiler* c, uint16_t target, bool open, int nz) {
	struct Emitter* e = &c->e;
	struct Jit* jit = c->jit;
	nzToW27(e, nz);
	if (open && jit->io.saving && (target & jit->io.mask)) {
		ticksAdd(e, X_T, -jit->io.saving);
	}
	struct Link* link = &c->block->links[c->block->linkCount++];
	link->site = aB(e, NULL);
	link->stub = e->p;
	link->target = target;
	link->from = c->block;
	patchHere(e, link->site);
	aMovImm(e, 1, target);
	aMovImm64(e, 2, (uint64_t) (uintptr_t) link);
	aB(e, routine.link);
}

// The ticks an instruction took, and a look at the console when they reach its deadline
static void spend(struct Compiler* c, int ticks, uint32_t next) {
	struct Emitter* e = &c->e;
	aDpImm(e, A_ADDS_IMM | W64, X_T, X_T, (unsigned) ticks);
	struct Cold* k = addCold(c, COLD_DUE, aBcond(e, C_PL, NULL));
	k->packed = next;
	k->back = e->p;
}

// The whole instruction on the interpreter instead, from cold code
static void coldStep(struct Compiler* c, const struct Inst* in, bool openIn, uint8_t* from) {
	struct Cold* k = addCold(c, COLD_STEP, from);
	k->packed = in->pc | (uint32_t) openIn << 16 | (uint32_t) in->openOut << 17;
	k->in = in;
}

// A rewritten operand, read as the instruction runs
static void varOperand(struct Compiler* c, const struct Inst* in, int reg, int size) {
	ramLoad(&c->e, size == 1 ? L_LDRB : L_LDRH, reg, (uint16_t) (in->pc + 1));
}

// The 16 bits at the zero page address in w0, into w1
static void pointer(struct Emitter* e) {
	aLdst(e, L_LDRB, 1, X_RAM, 0, L_UXTW);
	aDpImm(e, A_ADD_IMM, 0, 0, 1);
	byte(e, 0);
	aLdst(e, L_LDRB, 0, X_RAM, 0, L_UXTW);
	aDp(e, A_ORR, 1, 1, 0, S_LSL, 8);
}

// The effective address into w1, from an operand read as it runs
static void varAddress(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	switch (in->mode) {
	case M_ZP:
		varOperand(c, in, 1, 1);
		return;
	case M_ZPX:
	case M_ZPY:
		varOperand(c, in, 1, 1);
		aDp(e, A_ADD, 1, 1, guestReg[in->mode == M_ZPX ? R_X : R_Y], S_LSL, 0);
		byte(e, 1);
		return;
	case M_ABS:
		varOperand(c, in, 1, 2);
		return;
	case M_ABX:
	case M_ABY:
		varOperand(c, in, 2, 2);
		aDp(e, A_ADD, 1, 2, guestReg[in->mode == M_ABX ? R_X : R_Y], S_LSL, 0);
		return;
	case M_IZX:
		varOperand(c, in, 0, 1);
		aDp(e, A_ADD, 0, 0, guestReg[R_X], S_LSL, 0);
		byte(e, 0);
		break;
	default:
		varOperand(c, in, 0, 1);
		break;
	}
	pointer(e);
	if (in->mode == M_IZY) {
		aMov(e, 2, 1);
		aDp(e, A_ADD, 1, 1, guestReg[R_Y], S_LSL, 0);
	}
}

static void compareTop(struct Compiler* c) {
	aMovImm(&c->e, TMP, c->jit->io.ramTop);
	aDp(&c->e, A_SUBS, ZR, 1, TMP, S_LSL, 0);
}

// The effective address into w1; a value there may be an I/O register's, which sends the whole
// instruction to the interpreter unless its access is the console's to make (io).
static void address(struct Compiler* c, const struct Inst* in, bool openIn) {
	struct Emitter* e = &c->e;
	if (in->var) {
		varAddress(c, in);
		if (in->mode < M_ABS) {
			return;
		}
	} else switch (in->mode) {
	case M_ZP:
	case M_ABS:
		aMovImm(e, 1, in->operand);
		return;
	case M_ZPX:
	case M_ZPY:
		aDpImm(e, A_ADD_IMM, 1, guestReg[in->mode == M_ZPX ? R_X : R_Y], in->operand);
		byte(e, 1);
		return;
	case M_ABX:
	case M_ABY:
		aAddImm(e, 1, guestReg[in->mode == M_ABX ? R_X : R_Y], in->operand, TMP);
		break;
	case M_IZX:
		aDpImm(e, A_ADD_IMM, 0, guestReg[R_X], in->operand);
		byte(e, 0);
		pointer(e);
		break;
	case M_IZY:
	case M_IZP:
		if (in->operand == 0xFF) {
			aLdrb(e, 1, X_RAM, 0xFF);
			aLdrb(e, 0, X_RAM, 0);
			aDp(e, A_ORR, 1, 1, 0, S_LSL, 8);
		} else {
			ramLoad(e, L_LDRH, 1, in->operand);
		}
		if (in->mode == M_IZY) {
			aMov(e, 2, 1);
			aDp(e, A_ADD, 1, 1, guestReg[R_Y], S_LSL, 0);
		}
		break;
	default:
		return;
	}
	if (in->mayIo && !in->io) {
		compareTop(c);
		coldStep(c, in, openIn, aBcond(e, C_HS, NULL));
	}
	// A carry into the next page costs more
	if (in->crossCost) {
		if (in->mode == M_IZY || in->var) {
			aDp(e, A_EOR, 2, 2, 1, S_LSL, 0);
			aLogicImm(e, A_ANDS_IMM, ZR, 2, 0xFF00);
			ticksAdd(e, 3, in->crossCost);
			aCselX(e, X_T, 3, X_T, C_NE);
		} else {
			aDpImm(e, A_SUBS_IMM, ZR, guestReg[in->mode == M_ABX ? R_X : R_Y], 0xFF - (in->operand & 0xFF));
			ticksAdd(e, 3, in->crossCost);
			aCselX(e, X_T, 3, X_T, C_HI);
		}
	}
}

// The console's read or write for the address in w1
static void ioCall(struct Compiler* c, const struct Inst* in, const uint8_t* to) {
	aMovImm(&c->e, 0, (uint32_t) (in->cost - c->jit->io.accessTicks));
	aBl(&c->e, to);
}

// Sends an address in w1 that is outside the RAM to the console's read or write
static struct Cold* ioCheck(struct Compiler* c, const struct Inst* in, int kind) {
	if (!in->mayIo || !in->io) {
		return NULL;
	}
	compareTop(c);
	struct Cold* k = addCold(c, kind, aBcond(&c->e, C_HS, NULL));
	k->in = in;
	return k;
}

// The operand byte into w0, or a constant
static bool operand(struct Compiler* c, const struct Inst* in, bool openIn, uint8_t* imm) {
	struct Emitter* e = &c->e;
	if (in->mode == M_IMM && in->var) {
		varOperand(c, in, 0, 1);
		return false;
	}
	if (in->mode == M_IMM) {
		*imm = (uint8_t) in->operand;
		return true;
	}
	if (!in->var && in->mode == M_ABS && in->mayIo) {
		// Always an I/O register
		aMovImm(e, 1, in->operand);
		ioCall(c, in, routine.ioRead);
	} else if (!in->var && (in->mode == M_ZP || in->mode == M_ABS)) {
		ramLoad(e, L_LDRB, 0, in->operand);
	} else {
		address(c, in, openIn);
		struct Cold* io = ioCheck(c, in, COLD_IO_READ);
		aLdst(e, L_LDRB, 0, X_RAM, 1, L_UXTW);
		if (io) {
			io->back = e->p;
		}
	}
	return false;
}

// The operand in w0 whichever it is
static void operandW0(struct Compiler* c, const struct Inst* in, bool openIn) {
	uint8_t imm = 0;
	if (operand(c, in, openIn, &imm)) {
		aMovImm(&c->e, 0, imm);
	}
}

// A byte (register value) to the address in w1; a write where code was compiled from goes to the
// helper.
static void store(struct Compiler* c, int value) {
	struct Emitter* e = &c->e;
	aLdst(e, L_LDRB, 3, X_MAP, 1, L_UXTW);
	struct Cold* k = addCold(c, COLD_WRITE, aCbnz(e, 3, NULL));
	k->value = value;
	aLdst(e, L_STRB, value, X_RAM, 1, L_UXTW);
	k->back = e->p;
}

static void push(struct Compiler* c, int value) {
	struct Emitter* e = &c->e;
	int s = guestReg[R_S];
	aDpImm(e, A_ADD_IMM, 1, s, 0x100);
	store(c, value);
	aDpImm(e, A_SUB_IMM, s, s, 1);
	byte(e, s);
}

static void pull(struct Compiler* c, int dst) {
	struct Emitter* e = &c->e;
	int s = guestReg[R_S];
	aDpImm(e, A_ADD_IMM, s, s, 1);
	byte(e, s);
	aDpImm(e, A_ADD_IMM, 1, s, 0x100);
	aLdst(e, L_LDRB, dst, X_RAM, 1, L_UXTW);
}

// A flag in P from the low bit of a register
static void flagFrom(struct Emitter* e, int flag, int reg) {
	aBfi(e, W_P, reg, (unsigned) __builtin_ctz((unsigned) flag), 1);
}

// The flags in P with bit 4 and 5 set, as PHP pushes it, into w0
static void materializeP(struct Compiler* c) {
	struct Emitter* e = &c->e;
	nzToW27(e, c->nz);
	c->nz = W_NZ;
	aAddImmX(e, 2, X_JIT, JIT(pOfNz));
	aLdst(e, L_LDRB, 0, 2, W_NZ, L_UXTW);
	aDp(e, A_ORR, 0, 0, W_P, S_LSL, 0);
	aLogicImm(e, A_ORR_IMM, 0, 0, FLAG_B | FLAG_U);
}

static void shiftOp(struct Compiler* c, int kind, int reg) {
	struct Emitter* e = &c->e;
	switch (kind) {
	case K_ASL:
		aLslImm(e, reg, reg, 1);
		aLsrImm(e, 2, reg, 8);
		flagFrom(e, FLAG_C, 2);
		byte(e, reg);
		break;
	case K_LSR:
		flagFrom(e, FLAG_C, reg);
		aLsrImm(e, reg, reg, 1);
		break;
	case K_ROL:
		aAndBits(e, 2, W_P, 0, 1);
		aDp(e, A_ORR, reg, 2, reg, S_LSL, 1);
		aLsrImm(e, 2, reg, 8);
		flagFrom(e, FLAG_C, 2);
		byte(e, reg);
		break;
	case K_ROR:
		aAndBits(e, 2, W_P, 0, 1);
		flagFrom(e, FLAG_C, reg);
		aLsrImm(e, reg, reg, 1);
		aDp(e, A_ORR, reg, reg, 2, S_LSL, 7);
		break;
	}
}

// To the pc in w1, through the lookup table
static void jumpTo(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	aDpImm(e, A_ADDS_IMM | W64, X_T, X_T, (unsigned) in->cost);
	struct Cold* k = addCold(c, COLD_DUE, aBcond(e, C_PL, NULL));
	// The pc is only known as it runs: the due routine gets it from w1
	k->packed = 0xFFFFFFFF;
	k->value = in->openOut;
	k->back = e->p;
	struct Jit* jit = c->jit;
	if (in->openOut && jit->io.saving) {
		logicImm(e, A_ANDS_IMM, A_ANDS, ZR, 1, (uint32_t) jit->io.mask);
		ticksAdd(e, 2, -jit->io.saving);
		aCselX(e, X_T, 2, X_T, C_NE);
	}
	nzToW27(e, c->nz);
	dispatch(e);
}

static void emitInst(struct Compiler* c, const struct Inst* in, bool openIn, int* d) {
	struct Emitter* e = &c->e;
	uint32_t next = (uint32_t) (uint16_t) (in->pc + in->len) | (uint32_t) in->openOut << 16;
	int a = guestReg[R_A];
	uint8_t imm = 0;
	switch (in->kind) {
	case K_STEP:
	case K_STEP_JUMP:
		nzToW27(e, c->nz);
		c->nz = W_NZ;
		*d = -1;
		// A jump's target starts as every block does, with no fetch saving to count
		aMovImm(e, 1, in->pc | (uint32_t) openIn << 16 | (uint32_t) (in->kind == K_STEP && in->openOut) << 17);
		aBl(e, routine.step);
		if (in->kind == K_STEP_JUMP) {
			aLdrX(e, 2, X_JIT, JIT(cpu));
			aLdrh(e, 1, 2, CPU(pc));
			dispatch(e);
		}
		return;
	case K_LOAD:
		if (in->mode == M_IMM && !in->var) {
			aMovImm(e, guestReg[in->reg], (uint8_t) in->operand);
		} else {
			operand(c, in, openIn, &imm);
			aMov(e, guestReg[in->reg], 0);
		}
		c->nz = guestReg[in->reg];
		break;
	case K_STORE: {
		int value = in->reg == R_ZERO ? ZR : guestReg[in->reg];
		if (!in->var && in->mode == M_ABS && in->mayIo) {
			// Always an I/O register
			aMovImm(e, 1, in->operand);
			aMov(e, 2, value);
			ioCall(c, in, routine.ioWrite);
			break;
		}
		address(c, in, openIn);
		struct Cold* io = ioCheck(c, in, COLD_IO_WRITE);
		store(c, value);
		if (io) {
			io->value = value;
			io->back = e->p;
		}
		break;
	}
	case K_ORA:
	case K_AND:
	case K_EOR: {
		uint32_t op = in->kind == K_ORA ? A_ORR : in->kind == K_AND ? A_AND : A_EOR;
		if (operand(c, in, openIn, &imm)) {
			logicImm(e, in->kind == K_ORA ? A_ORR_IMM : in->kind == K_AND ? A_AND_IMM : A_EOR_IMM, op, a, a, imm);
		} else {
			aDp(e, op, a, a, 0, S_LSL, 0);
		}
		c->nz = a;
		break;
	}
	case K_ADC:
	case K_SBC:
		if (*d) {
			// Decimal mode is the interpreter's
			coldStep(c, in, openIn, aTbnz(e, W_P, 3, NULL));
		}
		operandW0(c, in, openIn);
		if (in->kind == K_SBC) {
			// Taking away is adding the complement
			aLogicImm(e, A_EOR_IMM, 0, 0, 0xFF);
		}
		aAndBits(e, 2, W_P, 0, 1);
		aDp(e, A_ADD, 3, a, 0, S_LSL, 0);
		aDp(e, A_ADD, 3, 3, 2, S_LSL, 0);
		// V: both operands' signs differ from the sum's
		aDp(e, A_EOR, 2, a, 3, S_LSL, 0);
		aDp(e, A_EOR, 4, 0, 3, S_LSL, 0);
		aDp(e, A_AND, 2, 2, 4, S_LSL, 0);
		aLsrImm(e, 2, 2, 7);
		flagFrom(e, FLAG_V, 2);
		aLsrImm(e, 2, 3, 8);
		flagFrom(e, FLAG_C, 2);
		aAndBits(e, a, 3, 0, 8);
		c->nz = a;
		break;
	case K_CMP:
		if (operand(c, in, openIn, &imm)) {
			aDpImm(e, A_SUBS_IMM, W_NZ, guestReg[in->reg], imm);
		} else {
			aDp(e, A_SUBS, W_NZ, guestReg[in->reg], 0, S_LSL, 0);
		}
		aCset(e, 2, C_HS);
		flagFrom(e, FLAG_C, 2);
		byte(e, W_NZ);
		c->nz = W_NZ;
		break;
	case K_BIT:
		operandW0(c, in, openIn);
		aLsrImm(e, 2, 0, 6);
		flagFrom(e, FLAG_V, 2);
		aDp(e, A_AND, 2, 0, a, S_LSL, 0);
		aLogicImm(e, A_AND_IMM, 3, 0, 0x80);
		aDp(e, A_ADD, W_NZ, 2, 3, S_LSL, 1);
		c->nz = W_NZ;
		break;
	case K_ASL:
	case K_LSR:
	case K_ROL:
	case K_ROR:
	case K_INC:
	case K_DEC: {
		bool memory = in->mode != M_ACC && in->mode != M_IMP;
		int reg = memory ? 0 : guestReg[in->reg];
		if (memory) {
			address(c, in, openIn);
			aLdst(e, L_LDRB, 0, X_RAM, 1, L_UXTW);
		}
		if (in->kind == K_INC || in->kind == K_DEC) {
			aDpImm(e, in->kind == K_INC ? A_ADD_IMM : A_SUB_IMM, reg, reg, 1);
			byte(e, reg);
		} else {
			shiftOp(c, in->kind, reg);
		}
		if (memory) {
			aMov(e, W_NZ, 0);
			c->nz = W_NZ;
			store(c, 0);
		} else {
			c->nz = reg;
		}
		break;
	}
	case K_TRANSFER:
		aMov(e, guestReg[in->dst], guestReg[in->reg]);
		if (in->dst != R_S) {
			c->nz = guestReg[in->dst];
		}
		break;
	case K_CLC:
		aLogicImm(e, A_AND_IMM, W_P, W_P, ~(uint32_t) FLAG_C);
		break;
	case K_SEC:
		aLogicImm(e, A_ORR_IMM, W_P, W_P, FLAG_C);
		break;
	case K_CLV:
		aLogicImm(e, A_AND_IMM, W_P, W_P, ~(uint32_t) FLAG_V);
		break;
	case K_CLD:
		aLogicImm(e, A_AND_IMM, W_P, W_P, ~(uint32_t) FLAG_D);
		*d = 0;
		break;
	case K_SED:
		aLogicImm(e, A_ORR_IMM, W_P, W_P, FLAG_D);
		*d = 1;
		break;
	case K_PUSH:
		push(c, guestReg[in->reg]);
		break;
	case K_PHP:
		materializeP(c);
		push(c, 0);
		break;
	case K_PULL:
		pull(c, guestReg[in->reg]);
		c->nz = guestReg[in->reg];
		break;
	case K_NOP:
		break;
	case K_BRANCH: {
		uint32_t taken = (uint32_t) in->operand | (uint32_t) in->takenOpenOut << 16;
		if (in->cond == C_ALWAYS) {
			spend(c, in->takenCost, taken);
			linkExit(c, in->operand, in->takenOpenOut, c->nz);
			return;
		}
		uint8_t* from;
		switch (in->cond) {
		case C_N:
			if (c->nz == W_NZ) {
				aLogicImm(e, A_ANDS_IMM, ZR, W_NZ, 0x180);
				from = aBcond(e, in->when ? C_NE : C_EQ, NULL);
			} else {
				from = in->when ? aTbnz(e, c->nz, 7, NULL) : aTbz(e, c->nz, 7, NULL);
			}
			break;
		case C_Z:
			if (c->nz == W_NZ) {
				aLogicImm(e, A_ANDS_IMM, ZR, W_NZ, 0xFF);
				from = aBcond(e, in->when ? C_EQ : C_NE, NULL);
			} else {
				from = in->when ? aCbz(e, c->nz, NULL) : aCbnz(e, c->nz, NULL);
			}
			break;
		case C_C:
			from = in->when ? aTbnz(e, W_P, 0, NULL) : aTbz(e, W_P, 0, NULL);
			break;
		default:
			from = in->when ? aTbnz(e, W_P, 6, NULL) : aTbz(e, W_P, 6, NULL);
			break;
		}
		struct Cold* k = addCold(c, COLD_TAKEN, from);
		k->in = in;
		k->packed = taken;
		break;
	}
	case K_JMP:
		if (in->var) {
			varOperand(c, in, 1, 2);
			jumpTo(c, in);
			return;
		}
		spend(c, in->cost, (uint32_t) in->operand | (uint32_t) in->openOut << 16);
		linkExit(c, in->operand, in->openOut, c->nz);
		return;
	case K_JSR: {
		uint16_t back = (uint16_t) (in->pc + 2);
		aMovImm(e, 0, back >> 8);
		push(c, 0);
		aMovImm(e, 0, back & 0xFF);
		push(c, 0);
		if (in->var) {
			varOperand(c, in, 1, 2);
			jumpTo(c, in);
			return;
		}
		spend(c, in->cost, (uint32_t) in->operand | (uint32_t) in->openOut << 16);
		linkExit(c, in->operand, in->openOut, c->nz);
		return;
	}
	case K_RTS:
		pull(c, 2);
		pull(c, 0);
		aDp(e, A_ORR, 1, 2, 0, S_LSL, 8);
		aDpImm(e, A_ADD_IMM, 1, 1, 1);
		aAndBits(e, 1, 1, 0, 16);
		jumpTo(c, in);
		return;
	}
	spend(c, in->cost, next);
}

static void emitCold(struct Compiler* c, struct Cold* k) {
	struct Emitter* e = &c->e;
	patchHere(e, k->from);
	switch (k->kind) {
	case COLD_STEP:
		nzToW27(e, k->nz);
		aMovImm(e, 1, k->packed);
		aBl(e, routine.step);
		aB(e, k->back);
		break;
	case COLD_DUE:
		nzToW27(e, k->nz);
		if (k->packed == 0xFFFFFFFF) {
			if (k->value) {
				aLogicImm(e, A_ORR_IMM, 1, 1, 0x10000);
			}
			aBl(e, routine.due);
			aLdrX(e, 2, X_JIT, JIT(cpu));
			aLdrh(e, 1, 2, CPU(pc));
		} else {
			aMovImm(e, 1, k->packed);
			aBl(e, routine.due);
		}
		aB(e, k->back);
		break;
	case COLD_WRITE:
		aMov(e, 2, k->value);
		aMovImm64(e, 3, (uint64_t) (uintptr_t) c->block);
		aBl(e, routine.write);
		aB(e, k->back);
		break;
	case COLD_IO_READ:
		ioCall(c, k->in, routine.ioRead);
		aB(e, k->back);
		break;
	case COLD_IO_WRITE:
		aMov(e, 2, k->value);
		ioCall(c, k->in, routine.ioWrite);
		aB(e, k->back);
		break;
	case COLD_TAKEN: {
		const struct Inst* in = k->in;
		aDpImm(e, A_ADDS_IMM | W64, X_T, X_T, (unsigned) in->takenCost);
		uint8_t* due = aBcond(e, C_PL, NULL);
		uint8_t* resume = e->p;
		linkExit(c, in->operand, in->takenOpenOut, k->nz);
		patchHere(e, due);
		nzToW27(e, k->nz);
		aMovImm(e, 1, k->packed);
		aBl(e, routine.due);
		aB(e, resume);
		break;
	}
	}
}

bool backendCompile(struct Jit* jit, struct Block* block, const struct Inst* insts, int count) {
	struct Compiler* c = calloc(1, sizeof(*c));
	if (!c) {
		return false;
	}
	c->jit = jit;
	c->block = block;
	c->e = (struct Emitter) { jit->codeNext, jit->codeNext, jit->codeEnd };
	c->nz = W_NZ;
	block->entry = c->e.p;
	bool open = false;
	int d = -1;
	for (int i = 0; i < count; i++) {
		const struct Inst* in = &insts[i];
		int first = c->coldCount;
		emitInst(c, in, open, &d);
		// A whole instruction on the interpreter comes back after its look at the console
		for (int k = first; k < c->coldCount; k++) {
			if (c->cold[k].kind == COLD_STEP) {
				c->cold[k].back = c->e.p;
			}
		}
		open = in->openOut;
	}
	const struct Inst* last = &insts[count - 1];
	if (jitFallsThrough(last)) {
		linkExit(c, (uint16_t) (last->pc + last->len), last->openOut, c->nz);
	}
	for (int k = 0; k < c->coldCount; k++) {
		emitCold(c, &c->cold[k]);
	}
	bool fits = c->e.p <= c->e.end;
	if (fits) {
		flush(jit->codeNext, c->e.p);
		jit->codeNext = c->e.p;
	}
	free(c);
	return fits;
}
