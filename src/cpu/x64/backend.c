/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cpu/jit-compile.h"
#include "x64/emit.h"

#include <stddef.h>
#include <stdlib.h>

// Register use in generated code:
//   rbx  struct Jit       r12  the RAM (the zero page's memory, when the console maps its memory)
//   r13  the code map (nonzero where code was compiled from)
//   r14  ticks - deadline: negative until the console has something due
//   r8 r9 r10 r11  A X Y S       rsi  N and Z (jit-compile.h)      r15  C (0 or 1)
//   rdi  V (0 or 1)              rbp  P's other bits (I, D, B, U)
//   rax rcx rdx  scratch. The shared routines take a pc and whether the fetch saving is counted
//   (bit 16) in ecx.

#define JIT(field) M(RBX, (int32_t) offsetof(struct Jit, field))
#define CPU(field) M(RAX, (int32_t) offsetof(struct M6502, field))

enum {
	R_JIT = RBX,
	R_RAM = R12,
	R_MAP = R13,
	R_T = R14,
	R_C = R15,
	R_NZ = RSI,
	R_V = RDI,
	R_P = RBP,
};

static const int guestReg[4] = { R8, R9, R10, R11 };

static struct {
	uint8_t* enter;
	uint8_t* leaveStored;
	uint8_t* link;
	uint8_t* due;
	uint8_t* step;
	uint8_t* write;
	uint8_t* ioRead;
	uint8_t* ioWrite;
	uint8_t* recheck;
	uint8_t* dispatch;
} routine;

void backendPatch(uint8_t* site, const void* target) {
	patchRel32(site, target);
}

// Calls a C function anywhere in the address space.
static void callAbs(struct Emitter* e, const void* fn) {
	xMovI64(e, RAX, (uint64_t) (uintptr_t) fn);
	xCallR(e, RAX);
}

// The guest's registers and flags into the CPU, and back.
static void storeGuest(struct Emitter* e) {
	xLoad(e, 8, RAX, JIT(cpu));
	xStore(e, 1, CPU(a), R8);
	xStore(e, 1, CPU(x), R9);
	xStore(e, 1, CPU(y), R10);
	xStore(e, 1, CPU(s), R11);
	xMovzx(e, RDX, 1, MI(R_JIT, R_NZ, 1, (int32_t) offsetof(struct Jit, pOfNz)));
	xAluRR(e, X_OR, 4, R(RDX), R_P);
	xAluRR(e, X_OR, 4, R(RDX), R_C);
	xMovRR(e, 4, RCX, R_V);
	xShiftI(e, X_SHL, 4, R(RCX), 6);
	xAluRR(e, X_OR, 4, R(RDX), RCX);
	xStore(e, 1, CPU(p), RDX);
}

static void loadGuest(struct Emitter* e) {
	xLoad(e, 8, RAX, JIT(cpu));
	xMovzx(e, R8, 1, CPU(a));
	xMovzx(e, R9, 1, CPU(x));
	xMovzx(e, R10, 1, CPU(y));
	xMovzx(e, R11, 1, CPU(s));
	xMovzx(e, RDX, 1, CPU(p));
	xMovzx(e, R_NZ, 2, MI(R_JIT, RDX, 2, (int32_t) offsetof(struct Jit, nzOfP)));
	xMovRR(e, 4, R_C, RDX);
	xAluI(e, X_AND, 4, R(R_C), FLAG_C);
	xMovRR(e, 4, R_V, RDX);
	xShiftI(e, X_SHR, 4, R(R_V), 6);
	xAluI(e, X_AND, 4, R(R_V), 1);
	xMovRR(e, 4, R_P, RDX);
	xAluI(e, X_AND, 4, R(R_P), FLAG_I | FLAG_D | FLAG_B | FLAG_U);
}

// The clock from r14, and r14 from the clock
static void storeTicks(struct Emitter* e) {
	xLoad(e, 8, RDX, JIT(deadline));
	xAluRR(e, X_ADD, 8, R(RDX), R_T);
	xLoad(e, 8, RAX, JIT(ticks));
	xStore(e, 8, M(RAX, 0), RDX);
}

static void loadTicks(struct Emitter* e) {
	xLoad(e, 8, RAX, JIT(ticks));
	xLoad(e, 8, R_T, M(RAX, 0));
	xAluRM(e, X_SUB, 8, R_T, JIT(deadline));
}

// Everything to the console, the pc and fetch saving from ecx
static void storeAll(struct Emitter* e) {
	xStore(e, 4, JIT(exitPc), RCX);
	storeGuest(e);
	storeTicks(e);
	xLoad(e, 4, RCX, JIT(exitPc));
	xLoad(e, 8, RAX, JIT(cpu));
	xStore(e, 2, CPU(pc), RCX);
	xShiftI(e, X_SHR, 4, R(RCX), 16);
	xLoad(e, 8, RAX, JIT(open));
	xStore(e, 1, M(RAX, 0), RCX);
	xAluI(e, X_AND, 4, JIT(exitPc), 0xFFFF);
}

static void restoreHost(struct Emitter* e) {
	xLoad(e, 8, RSP, JIT(sp));
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xPop(e, R15);
	xPop(e, R14);
	xPop(e, R13);
	xPop(e, R12);
	xPop(e, RBP);
	xPop(e, RBX);
	xRet(e);
}

bool backendInit(struct Jit* jit) {
	struct Emitter e = { jit->codeNext, jit->codeNext, jit->codeEnd };

	// int enter(struct Jit* jit, void* entry)
	routine.enter = e.p;
	xPush(&e, RBX);
	xPush(&e, RBP);
	xPush(&e, R12);
	xPush(&e, R13);
	xPush(&e, R14);
	xPush(&e, R15);
	xAluI(&e, X_SUB, 8, R(RSP), 8);
	xMovRR(&e, 8, R_JIT, RDI);
	xStore(&e, 8, JIT(sp), RSP);
	xPush(&e, RSI);
	xLoad(&e, 8, R_RAM, JIT(ram));
	xLoad(&e, 8, R_MAP, JIT(codeMap));
	loadTicks(&e);
	loadGuest(&e);
	xPop(&e, RAX);
	xJmpR(&e, RAX);

	// Leaving with everything stored already
	routine.leaveStored = e.p;
	xMovI(&e, RAX, EXIT_LEAVE);
	restoreHost(&e);

	// A jump to a pc (ecx) with no code: the lookup table's empty entries
	jit->missRoutine = e.p;
	storeAll(&e);
	xMovI(&e, RAX, EXIT_LOOKUP);
	restoreHost(&e);

	// A direct jump not linked yet: its target in ecx, the link in rdx
	routine.link = e.p;
	xStore(&e, 8, JIT(exitLink), RDX);
	storeAll(&e);
	xMovI(&e, RAX, EXIT_LINK);
	restoreHost(&e);

	// Called when r14 reaches 0, with the next pc in ecx: the console runs what is due
	routine.due = e.p;
	xAluI(&e, X_SUB, 8, R(RSP), 8);
	storeAll(&e);
	xMovRR(&e, 8, RDI, R_JIT);
	callAbs(&e, (const void*) jitHelperDue);
	xTest(&e, 1, R(RAX), RAX);
	xJcc(&e, CC_NE, routine.leaveStored);
	loadTicks(&e);
	loadGuest(&e);
	xAluI(&e, X_ADD, 8, R(RSP), 8);
	xRet(&e);

	// An instruction on the interpreter: ecx as jitHelperStep's packed
	routine.step = e.p;
	xAluI(&e, X_SUB, 8, R(RSP), 8);
	xPush(&e, RCX);
	xPush(&e, RCX);
	storeGuest(&e);
	storeTicks(&e);
	xPop(&e, RSI);
	xPop(&e, RSI);
	xMovRR(&e, 8, RDI, R_JIT);
	callAbs(&e, (const void*) jitHelperStep);
	xTest(&e, 1, R(RAX), RAX);
	xJcc(&e, CC_NE, routine.leaveStored);
	loadTicks(&e);
	loadGuest(&e);
	xAluI(&e, X_ADD, 8, R(RSP), 8);
	xRet(&e);

	// A write into compiled code: the address in ecx, the byte in edx, the block running in rax.
	// Keeps every register.
	routine.write = e.p;
	xPush(&e, RAX);
	xPush(&e, RCX);
	xPush(&e, RDX);
	xPush(&e, RSI);
	xPush(&e, RDI);
	xPush(&e, R8);
	xPush(&e, R9);
	xPush(&e, R10);
	xPush(&e, R11);
	xMovRR(&e, 8, RDI, R_JIT);
	xMovzx(&e, RSI, 1, R(RDX));
	xShiftI(&e, X_SHL, 4, R(RSI), 16);
	xMovzx(&e, RCX, 2, R(RCX));
	xAluRR(&e, X_OR, 4, R(RSI), RCX);
	xMovRR(&e, 8, RDX, RAX);
	callAbs(&e, (const void*) jitHelperWrite);
	xTest(&e, 1, R(RAX), RAX);
	uint8_t* kept = xJcc(&e, CC_E, NULL);
	// The block was written: it stops at the end of this instruction
	xAluRR(&e, X_ADD, 8, JIT(deadline), R_T);
	xMovI(&e, R_T, 0);
	patchHere(&e, kept);
	xPop(&e, R11);
	xPop(&e, R10);
	xPop(&e, R9);
	xPop(&e, R8);
	xPop(&e, RDI);
	xPop(&e, RSI);
	xPop(&e, RDX);
	xPop(&e, RCX);
	xPop(&e, RAX);
	xRet(&e);

	// An instruction's last access, outside the RAM: the address in ecx (with the bus's value before
	// it in bits 16-23 for a read, 24-31 for a write), its ticks before it in
	// eax; the byte read comes back in eax, the byte to write is in edx. They keep the guest's
	// registers and take the ticks from ioT.
	for (int write = 0; write < 2; write++) {
		*(write ? &routine.ioWrite : &routine.ioRead) = e.p;
		xPush(&e, RSI);
		xPush(&e, RDI);
		xPush(&e, R8);
		xPush(&e, R9);
		xPush(&e, R10);
		xPush(&e, R11);
		xAluI(&e, X_SUB, 8, R(RSP), 8);
		if (write) {
			xMovRR(&e, 4, RSI, RCX);
			xAluI(&e, X_AND, 4, R(RSI), (int32_t) 0xFF00FFFF);
			xMovzx(&e, RDX, 1, R(RDX));
			xShiftI(&e, X_SHL, 4, R(RDX), 16);
			xAluRR(&e, X_OR, 4, R(RSI), RDX);
		} else {
			xMovRR(&e, 4, RSI, RCX);
		}
		xMovRR(&e, 4, RDX, RAX);
		xMovRR(&e, 8, RCX, R_T);
		xMovRR(&e, 8, RDI, R_JIT);
		callAbs(&e, write ? (const void*) jitHelperIoWrite : (const void*) jitHelperIoRead);
		if (!write) {
			xMovzx(&e, RAX, 1, R(RAX));
		}
		xLoad(&e, 8, R_T, JIT(ioT));
		xAluI(&e, X_ADD, 8, R(RSP), 8);
		xPop(&e, R11);
		xPop(&e, R10);
		xPop(&e, R9);
		xPop(&e, R8);
		xPop(&e, RDI);
		xPop(&e, RSI);
		xRet(&e);
	}

	// A jump to the pc in ecx, through the lookup table
	routine.dispatch = e.p;
	xLoad(&e, 8, RAX, JIT(lookup));
	xJmpM(&e, MI(RAX, RCX, 8, 0));

	// A block entered (at rdx) whose map shows something else: through the lookup table to the
	// pc in ecx, or out if the table has that block too
	routine.recheck = e.p;
	xLoad(&e, 8, RAX, JIT(lookup));
	xLoad(&e, 8, RAX, MI(RAX, RCX, 8, 0));
	xAluRR(&e, X_CMP, 8, R(RAX), RDX);
	xJcc(&e, CC_E, jit->missRoutine);
	xJmpR(&e, RAX);

	if (e.p > e.end) {
		return false;
	}
	jit->codeNext = e.p;
	return true;
}

int backendEnter(struct Jit* jit, void* entry) {
	return ((int (*)(struct Jit*, void*)) (void*) routine.enter)(jit, entry);
}

// --- Compiling a block

enum ColdKind {
	COLD_STEP,
	// On the interpreter, then on from where it went
	COLD_STEP_JUMP,
	// (zp),Y carried into the next page: its dummy read, a page short, must be quiet (jit.c)
	COLD_DUMMY,
	COLD_DUE,
	COLD_WRITE,
	COLD_TAKEN,
	COLD_IO_READ,
	COLD_IO_WRITE,
};

struct Cold {
	int kind;
	// The jump here from the body, and where to go back to
	uint8_t* from;
	uint8_t* back;
	int nz;
	// The instruction's end
	uint8_t* end;
	uint32_t packed;
	int value;
	const struct Inst* in;
};

struct Compiler {
	struct Jit* jit;
	struct Block* block;
	struct Emitter e;
	// Where N and Z come from: a register holding a byte, or rsi in jit-compile.h's form
	int nz;
	struct Cold cold[MAX_BLOCK_INSTS * 6];
	int coldCount;
	// The instruction can't reach the deadline (it was checked before it ran)
	bool noCheck;
};

static struct Cold* addCold(struct Compiler* c, int kind, uint8_t* from) {
	struct Cold* k = &c->cold[c->coldCount++];
	*k = (struct Cold) { .kind = kind, .from = from, .nz = c->nz };
	return k;
}

static void nzToRsi(struct Emitter* e, int nz) {
	if (nz != R_NZ) {
		xMovRR(e, 4, R_NZ, nz);
	}
}

// A direct jump to target that can be linked, after ticks the fetch saving gives back
static void linkExit(struct Compiler* c, uint16_t target, bool open, int nz) {
	struct Emitter* e = &c->e;
	struct Jit* jit = c->jit;
	nzToRsi(e, nz);
	if (open && jit->io.saving && (target & jit->io.mask)) {
		xAluI(e, X_SUB, 8, R(R_T), jit->io.saving);
	}
	struct Link* link = &c->block->links[c->block->linkCount++];
	link->site = xJmp(e, NULL);
	link->stub = e->p;
	link->target = target;
	link->from = c->block;
	patchHere(e, link->site);
	xMovI(e, RCX, target);
	xMovI64(e, RDX, (uint64_t) (uintptr_t) link);
	xJmp(e, routine.link);
}

// The ticks an instruction took, and a look at the console when they reach its deadline
static void spend(struct Compiler* c, int ticks, uint32_t next) {
	struct Emitter* e = &c->e;
	if (ticks) {
		xAluI(e, X_ADD, 8, R(R_T), ticks);
	}
	if (c->noCheck) {
		return;
	}
	struct Cold* k = addCold(c, COLD_DUE, xJcc(e, CC_NS, NULL));
	k->packed = next;
	k->back = e->p;
}

// The whole instruction on the interpreter instead, from cold code
static bool jumps(const struct Inst* in) {
	return in->kind == K_BRANCH || in->kind == K_JMP || in->kind == K_JSR || in->kind == K_RTS;
}

// Runs in on the interpreter from here, then on after it or from where it went
static struct Cold* coldStep(struct Compiler* c, const struct Inst* in, bool openIn, uint8_t* from) {
	struct Cold* k = addCold(c, jumps(in) ? COLD_STEP_JUMP : COLD_STEP, from);
	k->packed = in->pc | (uint32_t) openIn << 16 | (uint32_t) (!jumps(in) && in->openOut) << 17;
	k->in = in;
	return k;
}

// Memory at a fixed address that map (rmap or wmap's entry for it) makes plain: through r12 when it
// is near, else through scratch
static struct Opnd hostAt(struct Compiler* c, uintptr_t map, uint16_t address, int scratch) {
	struct Jit* jit = c->jit;
	if (!jit->mapped) {
		return M(R_RAM, address);
	}
	intptr_t d = (intptr_t) (map - jit->zpHost);
	if (d >= INT32_MIN && d <= INT32_MAX - 0x10000) {
		return M(R_RAM, (int32_t) d + address);
	}
	xMovI64(&c->e, scratch, (uint64_t) (map + address));
	return M(scratch, 0);
}

// The same with the address in ecx
static struct Opnd hostAtRcx(struct Compiler* c, uintptr_t map, int scratch) {
	struct Jit* jit = c->jit;
	if (!jit->mapped) {
		return MI(R_RAM, RCX, 1, 0);
	}
	intptr_t d = (intptr_t) (map - jit->zpHost);
	if (d >= INT32_MIN && d <= INT32_MAX - 0x10000) {
		return MI(R_RAM, RCX, 1, (int32_t) d);
	}
	xMovI64(&c->e, scratch, (uint64_t) map);
	return MI(scratch, RCX, 1, 0);
}

static uintptr_t mapOf(const struct Jit* jit, uint16_t address, bool write) {
	return (write ? jit->wmap : jit->rmap)[address >> JIT_CHUNK_SHIFT];
}

// A rewritten operand, read as the instruction runs
static void varOperand(struct Compiler* c, const struct Inst* in, int reg, int size) {
	uint16_t at = (uint16_t) (in->pc + 1);
	xMovzx(&c->e, reg, size, hostAt(c, mapOf(c->jit, at, false), at, reg));
}

// A zero page address in eax that must be in its plain part, a pointer's two bytes when pair
static void zpCheck(struct Compiler* c, const struct Inst* in, bool openIn, bool pair) {
	struct Emitter* e = &c->e;
	uint32_t low = c->jit->zpLow;
	if (!low) {
		return;
	}
	xAluI(e, X_CMP, 4, R(RAX), (int32_t) low);
	coldStep(c, in, openIn, xJcc(e, CC_B, NULL));
	if (pair) {
		xAluI(e, X_CMP, 4, R(RAX), 0xFF);
		coldStep(c, in, openIn, xJcc(e, CC_E, NULL));
	}
}

// The effective address into ecx, from an operand read as it runs
static void varAddress(struct Compiler* c, const struct Inst* in, bool openIn) {
	struct Emitter* e = &c->e;
	switch (in->mode) {
	case M_ZP:
		varOperand(c, in, RCX, 1);
		return;
	case M_ZPX:
	case M_ZPY:
		varOperand(c, in, RCX, 1);
		xAluRR(e, X_ADD, 1, R(RCX), in->mode == M_ZPX ? R9 : R10);
		return;
	case M_ABS:
		varOperand(c, in, RCX, 2);
		return;
	case M_ABX:
	case M_ABY:
		varOperand(c, in, RDX, 2);
		xLea(e, 4, RCX, MI(RDX, in->mode == M_ABX ? R9 : R10, 1, 0));
		return;
	case M_IZX:
		varOperand(c, in, RAX, 1);
		xAluRR(e, X_ADD, 1, R(RAX), R9);
		break;
	default:
		varOperand(c, in, RAX, 1);
		break;
	}
	zpCheck(c, in, openIn, true);
	xMovzx(e, RCX, 1, MI(R_RAM, RAX, 1, 0));
	xAluI(e, X_ADD, 1, R(RAX), 1);
	xMovzx(e, RAX, 1, MI(R_RAM, RAX, 1, 0));
	xShiftI(e, X_SHL, 4, R(RAX), 8);
	xAluRR(e, X_OR, 4, R(RCX), RAX);
	if (in->mode == M_IZY) {
		xMovRR(e, 4, RDX, RCX);
		xAluRR(e, X_ADD, 4, R(RCX), R10);
	}
}

// A carry into the next page costs more (rdx: the address before the index)
static void crossCost(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (!in->crossCost) {
		return;
	}
	if (in->mode == M_IZY || in->var) {
		xAluRR(e, X_XOR, 4, R(RDX), RCX);
		xTestI(e, 4, R(RDX), 0xFF00);
		xLea(e, 8, RDX, M(R_T, in->crossCost));
		xCmov(e, CC_NE, 8, R_T, R(RDX));
	} else {
		xAluI(e, X_CMP, 4, R(in->mode == M_ABX ? R9 : R10), 0xFF - (in->operand & 0xFF));
		xLea(e, 8, RDX, M(R_T, in->crossCost));
		xCmov(e, CC_A, 8, R_T, R(RDX));
	}
}

// The effective address into ecx, and where its byte is. An address outside plain memory sends
// the instruction to the console's read or write (io, which the caller points back to after the
// access) or else to the interpreter. A map looked up as it runs goes into base.
static struct Opnd address(struct Compiler* c, const struct Inst* in, bool openIn, bool write, int base, struct Cold** io) {
	struct Emitter* e = &c->e;
	struct Jit* jit = c->jit;
	*io = NULL;
	bool zp = false;
	struct Opnd at = MI(R_RAM, RCX, 1, 0);
	bool dummy = false;
	if (in->var) {
		varAddress(c, in, openIn);
		zp = in->mode < M_ABS;
	} else switch (in->mode) {
	case M_ZP:
	case M_ABS:
		xMovI(e, RCX, in->operand);
		if (!in->mayIo) {
			return hostAtRcx(c, mapOf(jit, in->operand, write), base);
		}
		break;
	case M_ZPX:
	case M_ZPY:
		xMovRR(e, 4, RCX, in->mode == M_ZPX ? R9 : R10);
		xAluI(e, X_ADD, 1, R(RCX), (int8_t) in->operand);
		zp = true;
		break;
	case M_ABX:
	case M_ABY:
		xLea(e, 4, RCX, M(in->mode == M_ABX ? R9 : R10, in->operand));
		if (!in->mayIo) {
			at = hostAtRcx(c, mapOf(jit, in->operand, write), base);
		}
		break;
	case M_IZX:
		xMovRR(e, 4, RAX, R9);
		xAluI(e, X_ADD, 1, R(RAX), (int8_t) in->operand);
		zpCheck(c, in, openIn, true);
		xMovzx(e, RCX, 1, MI(R_RAM, RAX, 1, 0));
		xAluI(e, X_ADD, 1, R(RAX), 1);
		xMovzx(e, RAX, 1, MI(R_RAM, RAX, 1, 0));
		xShiftI(e, X_SHL, 4, R(RAX), 8);
		xAluRR(e, X_OR, 4, R(RCX), RAX);
		break;
	case M_IZY:
	case M_IZP:
		if (in->operand == 0xFF) {
			xMovzx(e, RCX, 1, M(R_RAM, 0xFF));
			xMovzx(e, RAX, 1, M(R_RAM, 0));
			xShiftI(e, X_SHL, 4, R(RAX), 8);
			xAluRR(e, X_OR, 4, R(RCX), RAX);
		} else {
			xMovzx(e, RCX, 2, M(R_RAM, in->operand));
		}
		if (in->mode == M_IZY) {
			xMovRR(e, 4, RDX, RCX);
			xAluRR(e, X_ADD, 4, R(RCX), R10);
			dummy = jit->mapped && (in->crossCost || write);
		}
		break;
	default:
		return MI(R_RAM, RCX, 1, 0);
	}
	if (dummy) {
		xMovRR(e, 4, RAX, RCX);
		xAluRR(e, X_XOR, 4, R(RAX), RDX);
		xTestI(e, 4, R(RAX), 0xFF00);
		struct Cold* k = addCold(c, COLD_DUMMY, xJcc(e, CC_NE, NULL));
		k->in = in;
		k->packed = in->pc | (uint32_t) openIn << 16 | (uint32_t) in->openOut << 17;
		k->back = e->p;
	}
	// The console's read or write counts the carry; the interpreter, its own
	if (in->io) {
		crossCost(c, in);
	}
	if (in->mayIo) {
		// Where it isn't plain memory
		uint8_t* away;
		if (zp) {
			if (!jit->zpLow) {
				return at;
			}
			xAluI(e, X_CMP, 4, R(RCX), (int32_t) jit->zpLow);
			away = xJcc(e, CC_B, NULL);
		} else if (!jit->mapped) {
			xAluI(e, X_CMP, 4, R(RCX), (int32_t) jit->io.ramTop);
			away = xJcc(e, CC_AE, NULL);
		} else {
			int32_t table = (int32_t) (write ? offsetof(struct Jit, wmap) : offsetof(struct Jit, rmap));
			if (in->banked) {
				xLoad(e, 8, base, M(R_JIT, table + (int32_t) ((in->operand >> JIT_CHUNK_SHIFT) * sizeof(uintptr_t))));
			} else {
				xMovzx(e, RCX, 2, R(RCX));
				xMovRR(e, 4, base, RCX);
				xShiftI(e, X_SHR, 4, R(base), JIT_CHUNK_SHIFT);
				xLoad(e, 8, base, MI(R_JIT, base, 8, table));
			}
			xTest(e, 8, R(base), base);
			away = xJcc(e, CC_E, NULL);
			at = MI(base, RCX, 1, 0);
		}
		if (in->io) {
			*io = addCold(c, write ? COLD_IO_WRITE : COLD_IO_READ, away);
			(*io)->in = in;
		} else {
			coldStep(c, in, openIn, away);
		}
	}
	if (!in->io) {
		crossCost(c, in);
	}
	return at;
}

// The console's read or write for the address in ecx
static void ioCall(struct Compiler* c, const struct Inst* in, const uint8_t* to) {
	xMovI(&c->e, RAX, (uint32_t) (in->cost - c->jit->io.accessTicks));
	xCall(&c->e, to);
}

// An I/O register at a fixed address
static bool fixedIo(const struct Inst* in) {
	return !in->var && !in->banked && (in->mode == M_ABS || in->mode == M_ZP) && in->mayIo;
}

// The operand byte into eax, or a constant
static bool operand(struct Compiler* c, const struct Inst* in, bool openIn, uint8_t* imm) {
	if (in->mode == M_IMM && in->var) {
		varOperand(c, in, RAX, 1);
		return false;
	}
	if (in->mode == M_IMM) {
		*imm = (uint8_t) in->operand;
		return true;
	}
	if (fixedIo(in)) {
		xMovI(&c->e, RCX, in->operand | (uint32_t) in->busBefore << 16);
		ioCall(c, in, routine.ioRead);
	} else if (!in->var && !in->mayIo && (in->mode == M_ZP || in->mode == M_ABS)) {
		xMovzx(&c->e, RAX, 1, hostAt(c, mapOf(c->jit, in->operand, false), in->operand, RAX));
	} else {
		struct Cold* io;
		struct Opnd at = address(c, in, openIn, false, RAX, &io);
		xMovzx(&c->e, RAX, 1, at);
		if (io) {
			io->back = c->e.p;
		}
	}
	return false;
}

// A byte (register value) to the address in ecx; a write where code was compiled from goes to the
// helper.
static void store(struct Compiler* c, int value, struct Opnd at) {
	struct Emitter* e = &c->e;
	xAluI(e, X_CMP, 1, MI(R_MAP, RCX, 1, 0), 0);
	struct Cold* k = addCold(c, COLD_WRITE, xJcc(e, CC_NE, NULL));
	k->value = value;
	xStore(e, 1, at, value);
	k->back = e->p;
}

// The stack page's byte at 0x100 + the register: through r12, as the stack is near the zero page
static struct Opnd stackAt(struct Compiler* c, int reg) {
	return MI(R_RAM, reg, 1, 0x100 + (int32_t) (intptr_t) (c->jit->stackHost - c->jit->zpHost));
}

// The stack pointer must be in [low, high] for the instruction's pushes and pulls to stay in the
// stack page's plain part
static void stackCheck(struct Compiler* c, const struct Inst* in, bool openIn, int low, int high) {
	struct Emitter* e = &c->e;
	if (!c->jit->stackLow) {
		return;
	}
	if (low < 0) {
		low = 0;
	}
	xLea(e, 4, RAX, M(R11, -low));
	xAluI(e, X_CMP, 4, R(RAX), high - low);
	coldStep(c, in, openIn, xJcc(e, CC_A, NULL));
}

static void push(struct Compiler* c, int value) {
	struct Emitter* e = &c->e;
	xLea(e, 4, RCX, M(R11, 0x100));
	store(c, value, stackAt(c, R11));
	xAluI(e, X_SUB, 1, R(R11), 1);
}

static void pull(struct Compiler* c, int dst) {
	struct Emitter* e = &c->e;
	xAluI(e, X_ADD, 1, R(R11), 1);
	xMovzx(e, dst, 1, stackAt(c, R11));
}

// ALU op on A with the operand
static void aluA(struct Compiler* c, int alu, bool isImm, uint8_t imm) {
	if (isImm) {
		xAluI(&c->e, alu, 1, R(R8), imm);
	} else {
		xAluRR(&c->e, alu, 1, R(R8), RAX);
	}
}

// The flags in P with bit 4 and 5 set, as PHP pushes it, into edx
static void materializeP(struct Compiler* c) {
	struct Emitter* e = &c->e;
	nzToRsi(e, c->nz);
	c->nz = R_NZ;
	xMovzx(e, RDX, 1, MI(R_JIT, R_NZ, 1, (int32_t) offsetof(struct Jit, pOfNz)));
	xAluRR(e, X_OR, 4, R(RDX), R_P);
	xAluRR(e, X_OR, 4, R(RDX), R_C);
	xMovRR(e, 4, RAX, R_V);
	xShiftI(e, X_SHL, 4, R(RAX), 6);
	xAluRR(e, X_OR, 4, R(RDX), RAX);
	xAluI(e, X_OR, 4, R(RDX), FLAG_B | FLAG_U);
}

static void shiftOp(struct Compiler* c, int kind, int reg) {
	struct Emitter* e = &c->e;
	switch (kind) {
	case K_ASL:
		xAluRR(e, X_ADD, 1, R(reg), reg);
		break;
	case K_LSR:
		xShiftI(e, X_SHR, 1, R(reg), 1);
		break;
	case K_ROL:
	case K_ROR:
		xBtI(e, 4, R(R_C), 0);
		xShiftI(e, kind == K_ROL ? X_RCL : X_RCR, 1, R(reg), 1);
		break;
	}
	xSetcc(e, CC_B, R(R_C));
}

// To the pc in ecx, through the lookup table
static void jumpTo(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	xAluI(e, X_ADD, 8, R(R_T), in->cost);
	struct Cold* k = addCold(c, COLD_DUE, xJcc(e, CC_NS, NULL));
	// The pc is only known as it runs: the due routine gets it from ecx
	k->packed = 0xFFFFFFFF;
	k->value = in->openOut;
	k->back = e->p;
	struct Jit* jit = c->jit;
	if (in->openOut && jit->io.saving) {
		xLea(e, 8, RDX, M(R_T, -jit->io.saving));
		xTestI(e, 4, R(RCX), (uint32_t) jit->io.mask);
		xCmov(e, CC_NE, 8, R_T, R(RDX));
	}
	nzToRsi(e, c->nz);
	xJmp(e, routine.dispatch);
}

// With an open bus: in is done as far as the interpreter is concerned (nothing of it can run there
// from here), for jitHelperStep or the exit to find the bus's value from
static void lastPc(struct Compiler* c, const struct Inst* in) {
	if (c->jit->io.bus && in->kind != K_STEP && in->kind != K_STEP_JUMP) {
		xStoreI(&c->e, 4, JIT(lastPc), in->pc);
	}
}

static void emitInst(struct Compiler* c, const struct Inst* in, bool openIn, int* d) {
	struct Emitter* e = &c->e;
	uint32_t next = (uint32_t) (uint16_t) (in->pc + in->len) | (uint32_t) in->openOut << 16;
	uint8_t imm = 0;
	bool isImm;
	struct Cold* io;
	struct Opnd at;
	c->noCheck = false;
	if (c->jit->io.stepAtDeadline && in->kind != K_STEP && in->kind != K_STEP_JUMP) {
		// Run to the deadline on the interpreter, which looks at the console between its accesses
		xAluI(e, X_CMP, 8, R(R_T), -in->maxCost);
		coldStep(c, in, openIn, xJcc(e, CC_GE, NULL));
		// (one that writes may have to stop, when it is to this block)
		c->noCheck = !in->io && !jitWrites(in);
	}
	if (in->kind == K_BRANCH || in->kind == K_JMP) {
		lastPc(c, in);
	}
	switch (in->kind) {
	case K_STEP:
	case K_STEP_JUMP:
		nzToRsi(e, c->nz);
		c->nz = R_NZ;
		*d = -1;
		// A jump's target starts as every block does, with no fetch saving to count
		xMovI(e, RCX, in->pc | (uint32_t) openIn << 16 | (uint32_t) (in->kind == K_STEP && in->openOut) << 17);
		xCall(e, routine.step);
		if (in->kind == K_STEP_JUMP) {
			xLoad(e, 8, RAX, JIT(cpu));
			xMovzx(e, RCX, 2, CPU(pc));
			xJmp(e, routine.dispatch);
		}
		return;
	case K_LOAD:
		if (in->mode == M_IMM && !in->var) {
			xMovI(e, guestReg[in->reg], (uint8_t) in->operand);
		} else {
			operand(c, in, openIn, &imm);
			xMovRR(e, 4, guestReg[in->reg], RAX);
		}
		c->nz = guestReg[in->reg];
		break;
	case K_STORE: {
		int value = in->reg == R_ZERO ? RDX : guestReg[in->reg];
		if (fixedIo(in)) {
			xMovI(e, RCX, in->operand | (uint32_t) in->busBefore << 24);
			if (in->reg == R_ZERO) {
				xMovI(e, RDX, 0);
			} else {
				xMovRR(e, 4, RDX, value);
			}
			ioCall(c, in, routine.ioWrite);
			break;
		}
		at = address(c, in, openIn, true, RAX, &io);
		if (in->reg == R_ZERO) {
			xMovI(e, RDX, 0);
		}
		store(c, value, at);
		if (io) {
			io->value = in->reg == R_ZERO ? -1 : value;
			io->back = e->p;
		}
		break;
	}
	case K_ORA:
	case K_AND:
	case K_EOR:
		isImm = operand(c, in, openIn, &imm);
		aluA(c, in->kind == K_ORA ? X_OR : in->kind == K_AND ? X_AND : X_XOR, isImm, imm);
		c->nz = R8;
		break;
	case K_ADC:
	case K_SBC:
		if (*d) {
			// Decimal mode is the interpreter's
			xTestI(e, 4, R(R_P), FLAG_D);
			coldStep(c, in, openIn, xJcc(e, CC_NE, NULL));
		}
		isImm = operand(c, in, openIn, &imm);
		xBtI(e, 4, R(R_C), 0);
		if (in->kind == K_ADC) {
			aluA(c, X_ADC, isImm, imm);
			xSetcc(e, CC_B, R(R_C));
		} else {
			xCmc(e);
			aluA(c, X_SBB, isImm, imm);
			xSetcc(e, CC_AE, R(R_C));
		}
		xSetcc(e, CC_O, R(R_V));
		c->nz = R8;
		if (*d && !c->jit->io.cmos) {
			// The NMOS chip's N and Z aren't the result's in decimal mode, where the interpreter ran it
			nzToRsi(e, c->nz);
			c->nz = R_NZ;
		}
		break;
	case K_CMP:
		isImm = operand(c, in, openIn, &imm);
		xMovRR(e, 4, R_NZ, guestReg[in->reg]);
		if (isImm) {
			xAluI(e, X_SUB, 1, R(R_NZ), imm);
		} else {
			xAluRR(e, X_SUB, 1, R(R_NZ), RAX);
		}
		xSetcc(e, CC_AE, R(R_C));
		c->nz = R_NZ;
		break;
	case K_BIT:
		operand(c, in, openIn, &imm);
		xMovRR(e, 4, R_V, RAX);
		xShiftI(e, X_SHR, 4, R(R_V), 6);
		xAluI(e, X_AND, 4, R(R_V), 1);
		xMovRR(e, 4, RDX, RAX);
		xAluRR(e, X_AND, 4, R(RDX), R8);
		xAluI(e, X_AND, 4, R(RAX), 0x80);
		xLea(e, 4, R_NZ, MI(RDX, RAX, 2, 0));
		c->nz = R_NZ;
		break;
	case K_ASL:
	case K_LSR:
	case K_ROL:
	case K_ROR:
	case K_INC:
	case K_DEC:
		if (in->mode == M_ACC || in->mode == M_IMP) {
			int reg = guestReg[in->reg];
			if (in->kind == K_INC || in->kind == K_DEC) {
				xAluI(e, in->kind == K_INC ? X_ADD : X_SUB, 1, R(reg), 1);
			} else {
				shiftOp(c, in->kind, reg);
			}
			c->nz = reg;
			break;
		}
		at = address(c, in, openIn, true, RDX, &io);
		xMovzx(e, RAX, 1, at);
		if (in->kind == K_INC || in->kind == K_DEC) {
			xAluI(e, in->kind == K_INC ? X_ADD : X_SUB, 1, R(RAX), 1);
		} else {
			shiftOp(c, in->kind, RAX);
		}
		xMovzx(e, R_NZ, 1, R(RAX));
		c->nz = R_NZ;
		store(c, RAX, at);
		break;
	case K_TRANSFER:
		xMovRR(e, 4, guestReg[in->dst], guestReg[in->reg]);
		if (in->dst != R_S) {
			c->nz = guestReg[in->dst];
		}
		break;
	case K_CLC:
		xMovI(e, R_C, 0);
		break;
	case K_SEC:
		xMovI(e, R_C, 1);
		break;
	case K_CLV:
		xMovI(e, R_V, 0);
		break;
	case K_CLD:
		xAluI(e, X_AND, 4, R(R_P), ~FLAG_D);
		*d = 0;
		break;
	case K_SED:
		xAluI(e, X_OR, 4, R(R_P), FLAG_D);
		*d = 1;
		break;
	case K_PUSH:
		stackCheck(c, in, openIn, (int) c->jit->stackLow, 0xFF);
		push(c, guestReg[in->reg]);
		break;
	case K_PHP:
		stackCheck(c, in, openIn, (int) c->jit->stackLow, 0xFF);
		materializeP(c);
		push(c, RDX);
		break;
	case K_PULL:
		stackCheck(c, in, openIn, (int) c->jit->stackLow, 0xFE);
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
		int cc;
		switch (in->cond) {
		case C_N:
			xTestI(e, 4, R(c->nz), 0x180);
			break;
		case C_Z:
			xTest(e, 1, R(c->nz), c->nz);
			break;
		case C_C:
			xTest(e, 4, R(R_C), R_C);
			break;
		default:
			xTest(e, 4, R(R_V), R_V);
			break;
		}
		if (in->cond == C_Z) {
			cc = in->when ? CC_E : CC_NE;
		} else {
			cc = in->when ? CC_NE : CC_E;
		}
		struct Cold* k = addCold(c, COLD_TAKEN, xJcc(e, cc, NULL));
		k->in = in;
		k->packed = taken;
		break;
	}
	case K_JMP:
		if (in->var) {
			varOperand(c, in, RCX, 2);
			jumpTo(c, in);
			return;
		}
		spend(c, in->cost, (uint32_t) in->operand | (uint32_t) in->openOut << 16);
		linkExit(c, in->operand, in->openOut, c->nz);
		return;
	case K_JSR: {
		stackCheck(c, in, openIn, (int) c->jit->stackLow + 1, 0xFF);
		lastPc(c, in);
		uint16_t back = (uint16_t) (in->pc + 2);
		xMovI(e, RAX, back >> 8);
		push(c, RAX);
		xMovI(e, RAX, back & 0xFF);
		push(c, RAX);
		if (in->var) {
			varOperand(c, in, RCX, 2);
			jumpTo(c, in);
			return;
		}
		spend(c, in->cost, (uint32_t) in->operand | (uint32_t) in->openOut << 16);
		linkExit(c, in->operand, in->openOut, c->nz);
		return;
	}
	case K_RTS: {
		stackCheck(c, in, openIn, (int) c->jit->stackLow, 0xFD);
		lastPc(c, in);
		pull(c, RCX);
		pull(c, RAX);
		xShiftI(e, X_SHL, 4, R(RAX), 8);
		xAluRR(e, X_OR, 4, R(RCX), RAX);
		xAluI(e, X_ADD, 4, R(RCX), 1);
		xMovzx(e, RCX, 2, R(RCX));
		jumpTo(c, in);
		return;
	}
	}
	spend(c, in->cost, next);
}

static void emitCold(struct Compiler* c, struct Cold* k) {
	struct Emitter* e = &c->e;
	patchHere(e, k->from);
	switch (k->kind) {
	case COLD_STEP:
		nzToRsi(e, k->nz);
		xMovI(e, RCX, k->packed);
		xCall(e, routine.step);
		xJmp(e, k->back);
		break;
	case COLD_DUMMY: {
		xLea(e, 4, RAX, M(RCX, -0x100));
		xMovzx(e, RAX, 2, R(RAX));
		xShiftI(e, X_SHR, 4, R(RAX), JIT_CHUNK_SHIFT);
		xAluI(e, X_CMP, 8, MI(R_JIT, RAX, 8, (int32_t) offsetof(struct Jit, rmap)), 0);
		xJcc(e, CC_NE, k->back);
		xTestI(e, 1, MI(R_JIT, RAX, 1, (int32_t) offsetof(struct Jit, chunkFlags)), CHUNK_BANKED);
		xJcc(e, CC_NE, k->back);
		nzToRsi(e, k->nz);
		xMovI(e, RCX, k->packed);
		xCall(e, routine.step);
		xJmp(e, k->end);
		break;
	}
	case COLD_STEP_JUMP:
		nzToRsi(e, k->nz);
		xMovI(e, RCX, k->packed);
		xCall(e, routine.step);
		xLoad(e, 8, RAX, JIT(cpu));
		xMovzx(e, RCX, 2, CPU(pc));
		xJmp(e, routine.dispatch);
		break;
	case COLD_DUE:
		nzToRsi(e, k->nz);
		if (k->packed == 0xFFFFFFFF) {
			xAluI(e, X_OR, 4, R(RCX), k->value << 16);
			xPush(e, RCX);
			xPush(e, RCX);
			xCall(e, routine.due);
			xPop(e, RCX);
			xPop(e, RCX);
			xMovzx(e, RCX, 2, R(RCX));
		} else {
			xMovI(e, RCX, k->packed);
			xCall(e, routine.due);
		}
		xJmp(e, k->back);
		break;
	case COLD_WRITE:
		if (k->value != RDX) {
			xMovRR(e, 4, RDX, k->value);
		}
		xMovI64(e, RAX, (uint64_t) (uintptr_t) c->block);
		xCall(e, routine.write);
		xJmp(e, k->back);
		break;
	case COLD_IO_READ:
		if (c->jit->io.bus) {
			xMovI(e, RCX, k->in->operand | (uint32_t) k->in->busBefore << 16);
		}
		ioCall(c, k->in, routine.ioRead);
		xJmp(e, k->back);
		break;
	case COLD_IO_WRITE:
		if (c->jit->io.bus) {
			xMovI(e, RCX, k->in->operand | (uint32_t) k->in->busBefore << 24);
		}
		if (k->value < 0) {
			xMovI(e, RDX, 0);
		} else if (k->value != RDX) {
			xMovRR(e, 4, RDX, k->value);
		}
		ioCall(c, k->in, routine.ioWrite);
		xJmp(e, k->back);
		break;
	case COLD_TAKEN: {
		const struct Inst* in = k->in;
		xAluI(e, X_ADD, 8, R(R_T), in->takenCost);
		if (c->jit->io.stepAtDeadline) {
			linkExit(c, in->operand, in->takenOpenOut, k->nz);
			break;
		}
		uint8_t* due = xJcc(e, CC_NS, NULL);
		uint8_t* resume = e->p;
		linkExit(c, in->operand, in->takenOpenOut, k->nz);
		patchHere(e, due);
		nzToRsi(e, k->nz);
		xMovI(e, RCX, k->packed);
		xCall(e, routine.due);
		xJmp(e, resume);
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
	c->nz = R_NZ;
	block->entry = c->e.p;
	uint8_t* wrongMap[2] = { NULL, NULL };
	if (block->checked) {
		unsigned chunk[2] = { block->pc >> JIT_CHUNK_SHIFT, (block->end - 1) >> JIT_CHUNK_SHIFT };
		uintptr_t map[2] = { block->mapFirst, block->mapLast };
		for (int i = 0; i < 1 + (chunk[1] != chunk[0]); i++) {
			xMovI64(&c->e, RAX, map[i]);
			xAluRR(&c->e, X_CMP, 8, M(R_JIT, (int32_t) (offsetof(struct Jit, rmap) + chunk[i] * sizeof(uintptr_t))), RAX);
			wrongMap[i] = xJcc(&c->e, CC_NE, NULL);
		}
	}
	bool open = false;
	int d = -1;
	for (int i = 0; i < count; i++) {
		const struct Inst* in = &insts[i];
		int first = c->coldCount;
		if (i && insts[i - 1].kind != K_BRANCH) {
			lastPc(c, &insts[i - 1]);
		}
		emitInst(c, in, open, &d);
		// A whole instruction on the interpreter comes back after its look at the console
		for (int k = first; k < c->coldCount; k++) {
			c->cold[k].end = c->e.p;
			if (c->cold[k].kind == COLD_STEP) {
				c->cold[k].back = c->e.p;
			}
		}
		open = in->openOut;
	}
	const struct Inst* last = &insts[count - 1];
	if (jitFallsThrough(last)) {
		if (last->kind != K_BRANCH) {
			lastPc(c, last);
		}
		linkExit(c, (uint16_t) (last->pc + last->len), last->openOut, c->nz);
	}
	for (int k = 0; k < c->coldCount; k++) {
		emitCold(c, &c->cold[k]);
	}
	if (wrongMap[0]) {
		for (int i = 0; i < 2; i++) {
			if (wrongMap[i]) {
				patchHere(&c->e, wrongMap[i]);
			}
		}
		xMovI(&c->e, RCX, block->pc);
		xMovI64(&c->e, RDX, (uint64_t) (uintptr_t) block->entry);
		xJmp(&c->e, routine.recheck);
	}
	bool fits = c->e.p <= c->e.end;
	if (fits) {
		jit->codeNext = c->e.p;
	}
	free(c);
	return fits;
}
