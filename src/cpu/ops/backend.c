/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cpu/jit-compile.h"

#include <stddef.h>
#include <string.h>

// The backend for hosts the recompiler can't make code for: a block becomes prepared operations,
// which one C function runs. The blocks, their links and everything else are jit.c's.
//
// A block is made twice. The quick operations count no time until the block ends: its first one
// sees that all of it fits before the deadline. If it doesn't, or once something happened that may
// have moved the deadline, the careful ones run, which count each instruction and look at the console
// when the deadline is reached.

// What a slow way out of an operation needs to know about its instruction
struct Site {
	// jitHelperStep's
	uint32_t packed;
	// The instruction before (jit->lastPc when this one starts) and this one, LAST_NONE without an
	// open bus, or LAST_KEEP: as it is
	uint32_t before, self;
	// Its ticks before its last access (all of them, for a jump), and more for an index carried into the next page
	int32_t ioBefore, cross;
	// The careful operation that counts its time, and the next instruction's first
	const struct Op* spend;
	const struct Op* next;
	struct Block* block;
	uint8_t busBefore;
	// Its last access may be the console's; it goes on from where the interpreter went
	bool io, jumps;
};

enum { LAST_KEEP = 0x20000 };

struct Op {
	const void* run;
	// A host address, a constant, or the operation a jump goes to
	uintptr_t a;
	uint16_t operand;
	// Ticks not counted yet when it starts, or that it counts
	int16_t ticks;
	// The struct Site's place in the code memory; a jump's jit->lastPc
	uint32_t site;
};

// --- The operations

#define READ_KINDS(X, M) \
	X(LDA, M) X(LDX, M) X(LDY, M) X(ORA, M) X(AND, M) X(EOR, M) X(ADC, M) X(SBC, M) X(CMP, M) X(CPX, M) X(CPY, M) X(BIT, M)
#define STORE_KINDS(X, M) X(STA, M) X(STX, M) X(STY, M) X(STZ, M)
#define CHANGE_KINDS(X, M) X(ASL, M) X(LSR, M) X(ROL, M) X(ROR, M) X(INC, M) X(DEC, M)

// How an operation gets at its data: a constant; a host address; the zero page or a page of plain
// memory, indexed; (zp),Y; the address an operation before it worked out; an I/O register. RAM and
// MAP are the two ways to find memory: below ramTop, or through the console's map.
#define READ_MODES(X) X(IMM) X(HOST) X(ZPX) X(ZPY) X(ABX) X(ABY) X(IZYRAM) X(IZYMAP) X(RAM) X(MAP) X(IO)
#define STORE_MODES(X) X(HOST) X(ZPX) X(ZPY) X(ABX) X(ABY) X(IZYRAM) X(IZYMAP) X(RAM) X(MAP) X(IO)
#define CHANGE_MODES(X) X(HOST) X(ZPX) X(ABX) X(RAM) X(MAP)

#define OTHERS(X) \
	X(ENTER) X(ENTER_MAP) X(MISS) X(UNLINKED) X(LINK) X(LINK_FAR) X(SPEND) X(RESUME) X(BEFORE) X(STEP) \
	X(BPL) X(BMI) X(BVC) X(BVS) X(BCC) X(BCS) X(BNE) X(BEQ) \
	X(JSR) X(JSR_PUSH) X(RTS) X(JUMP_VAR) \
	X(EA) X(EA_ZPX) X(EA_ZPY) X(EA_X) X(EA_Y) X(EA_IZX) X(EA_IZP) X(EA_IZY) \
	X(VAR8) X(VAR16) X(VAR_ZPX) X(VAR_ZPY) X(VAR_X) X(VAR_Y) X(VAR_IZX) X(VAR_IZP) X(VAR_IZY) \
	X(PHA) X(PHX) X(PHY) X(PHP) X(PLA) X(PLX) X(PLY) \
	X(TAX) X(TAY) X(TXA) X(TYA) X(TSX) X(TXS) X(INX) X(INY) X(DEX) X(DEY) \
	X(ASL_A) X(LSR_A) X(ROL_A) X(ROR_A) X(INC_A) X(DEC_A) X(CLC) X(SEC) X(CLV) X(CLD) X(SED)

#define NAME(kind, mode) OP_##kind##_##mode,
#define NAME_READS(mode) READ_KINDS(NAME, mode)
#define NAME_STORES(mode) STORE_KINDS(NAME, mode)
#define NAME_CHANGES(mode) CHANGE_KINDS(NAME, mode)
#define NAME_OTHER(name) OP_##name,
enum { READ_MODES(NAME_READS) STORE_MODES(NAME_STORES) CHANGE_MODES(NAME_CHANGES) OTHERS(NAME_OTHER) OP_COUNT };

enum { READ_KIND_COUNT = 12, STORE_KIND_COUNT = 4, CHANGE_KIND_COUNT = 6 };

// The modes in the lists' order
enum { READ_IMM, READ_HOST, READ_ZPX, READ_ZPY, READ_ABX, READ_ABY, READ_IZYRAM, READ_IZYMAP, READ_RAM, READ_MAP, READ_IO };
enum { STORE_HOST, STORE_ZPX, STORE_ZPY, STORE_ABX, STORE_ABY, STORE_IZYRAM, STORE_IZYMAP, STORE_RAM, STORE_MAP, STORE_IO };
enum { CHANGE_HOST, CHANGE_ZPX, CHANGE_ABX, CHANGE_RAM, CHANGE_MAP };

#define RARE(x) __builtin_expect(!!(x), 0)

// One copy of it, as its operations' addresses are kept (CMakeLists.txt keeps GCC from joining their
// jumps to the next one)
#ifdef __clang__
#define RUNNER __attribute__((noinline))
#else
#define RUNNER __attribute__((noinline, noclone))
#endif

// The clock as ticks past the deadline. A deadline further off than fits is brought nearer: the
// console is then looked at once for nothing.
static int32_t loadTicks(struct Jit* jit) {
	const int64_t far = 1 << 30;
	uint64_t const now = *jit->ticks;
	int64_t t = (int64_t) (now - jit->deadline);
	if (t < -far) {
		jit->deadline = now + (uint64_t) far;
		t = -far;
	}
	return t > far ? (int32_t) far : (int32_t) t;
}

// The same after an I/O access, which left its ticks in ioT
static int32_t ioTicks(struct Jit* jit) {
	const int64_t far = 1 << 30;
	if (RARE(jit->ioT < -far)) {
		jit->deadline -= (uint64_t) (-far - jit->ioT);
		return (int32_t) -far;
	}
	return (int32_t) jit->ioT;
}

static void setLast(struct Jit* jit, uint32_t pc) {
	if (pc != LAST_KEEP) {
		jit->lastPc = pc;
	}
}

// Whether the read a page short of address, for an index that carried, is of something that isn't
// quiet (jit.c)
static bool loudDummy(const struct Jit* jit, uint32_t address) {
	unsigned const chunk = (uint16_t) (address - 0x100) >> JIT_CHUNK_SHIFT;
	return !jit->rmap[chunk] && !(jit->chunkFlags[chunk] & CHUNK_BANKED);
}

// Runs operations from op until they stop, and returns why. Without a jit, fills in where each
// operation's code is.
RUNNER static int run(struct Jit* jit, const struct Op* op, const void** labels) {
	if (!jit) {
#define LABEL(kind, mode) &&L_##kind##_##mode,
#define LABEL_READS(mode) READ_KINDS(LABEL, mode)
#define LABEL_STORES(mode) STORE_KINDS(LABEL, mode)
#define LABEL_CHANGES(mode) CHANGE_KINDS(LABEL, mode)
#define LABEL_OTHER(name) &&L_##name,
		static const void* const all[] = { READ_MODES(LABEL_READS) STORE_MODES(LABEL_STORES) CHANGE_MODES(LABEL_CHANGES)
			OTHERS(LABEL_OTHER) };
		memcpy(labels, all, sizeof(all));
		return 0;
	}

	// N and Z are kept as in jit-compile.h; C is 0 or 1, V is bit 7 of v
	uint32_t a, x, y, s, nz, c, v, p, pc = 0;
	// The address an operation worked out for the next, and its ticks for a carry
	uint32_t ea = 0;
	int32_t extra = 0;
	int32_t t;
	uint8_t* const zp = (uint8_t*) jit->zpHost;
	const uint8_t* const map = jit->codeMap;
	const struct Site* site;

#define GO() goto *op->run
#define NEXT() do { op++; GO(); } while (0)
#define SITE(op) ((const struct Site*) (const void*) (jit->code + (op)->site))
#define LOAD_GUEST() do { \
	const struct M6502* const cpu = jit->cpu; \
	a = cpu->a; x = cpu->x; y = cpu->y; s = cpu->s; \
	p = cpu->p; nz = jit->nzOfP[p]; c = p & FLAG_C; v = p << 1; \
	p &= FLAG_I | FLAG_D | FLAG_B | FLAG_U; \
	t = loadTicks(jit); \
} while (0)
#define STATUS() (jit->pOfNz[nz] | p | c | (v >> 1 & FLAG_V))
#define STORE_GUEST() do { \
	struct M6502* const cpu = jit->cpu; \
	cpu->a = (uint8_t) a; cpu->x = (uint8_t) x; cpu->y = (uint8_t) y; cpu->s = (uint8_t) s; \
	cpu->p = (uint8_t) STATUS(); \
	*jit->ticks = jit->deadline + (uint64_t) (int64_t) t; \
} while (0)
// The same with the next pc, and in bit 16 whether the fetch saving is counted before it
#define STORE_ALL(next) do { \
	uint32_t const to = (next); \
	STORE_GUEST(); \
	jit->exitPc = to & 0xFFFF; jit->cpu->pc = (uint16_t) to; *jit->open = to >> 16; \
} while (0)
// The deadline is reached: the console runs what is due
#define DUE(next) do { \
	STORE_ALL(next); \
	if (jitHelperDue(jit)) { \
		return EXIT_LEAVE; \
	} \
	LOAD_GUEST(); \
} while (0)

	LOAD_GUEST();
	GO();

	// --- Blocks

L_ENTER:
	// The most ticks the quick operations can take, and the careful ones
	op = RARE(t + op->ticks >= 0) ? (const struct Op*) op->a : op + 1;
	GO();
L_ENTER_MAP:
	// Whether the map shows what the block was made from: a chunk's entry, and what it must be. If
	// not, on through the lookup table, or out if that has this block too.
	if (RARE(jit->rmap[op->operand] != op->a)) {
		const struct Op* const entry = (const struct Op*) (const void*) (jit->code + op->site);
		pc = (uint16_t) op->ticks;
		op = jit->lookup[pc];
		if (op == entry) {
			goto L_MISS;
		}
		GO();
	}
	NEXT();
L_MISS:
	STORE_ALL(pc);
	return EXIT_LOOKUP;
L_UNLINKED:
	jit->exitLink = (struct Link*) op->a;
	STORE_ALL(op->operand);
	return EXIT_LINK;
L_LINK:
#define FOLLOW(link) do { \
	const struct Op* const l = (link); \
	t += l->ticks; \
	jit->lastPc = l->site; \
	op = (const struct Op*) l->a; \
	GO(); \
} while (0)
	FOLLOW(op);
L_LINK_FAR:
	// To where the quick operations' jump at a goes
	t += op->ticks;
	op = (const struct Op*) ((const struct Op*) op->a)->a;
	GO();
L_SPEND:
	t += op->ticks;
	jit->lastPc = SITE(op)->self;
	if (RARE(t >= 0)) {
		DUE((uint32_t) op->a);
	}
	NEXT();
L_RESUME:
	// After an I/O access or a step: on with the quick operations if the next stretch fits (its most
	// ticks in site, this instruction's among them), else with the careful ones
	if (RARE(t + (int32_t) op->site >= 0)) {
		op = (const struct Op*) op->a;
		GO();
	}
	t += op->ticks;
	NEXT();
L_BEFORE:
	// An instruction that would run to the deadline is the interpreter's
	if (t + op->ticks >= 0) {
		site = SITE(op);
		goto step;
	}
	NEXT();
L_STEP:
	site = SITE(op);
	t += op->ticks;
	setLast(jit, site->before);
	STORE_GUEST();
	if (jitHelperStep(jit, site->packed)) {
		return EXIT_LEAVE;
	}
	LOAD_GUEST();
	if (site->jumps) {
		pc = jit->cpu->pc;
		op = jit->lookup[pc];
		GO();
	}
	NEXT();
stepAway:
	// The instruction at op can't be finished here, and has changed nothing
	site = SITE(op);
	t += op->ticks;
step:
	setLast(jit, site->before);
	STORE_GUEST();
	if (jitHelperStep(jit, site->packed)) {
		return EXIT_LEAVE;
	}
	LOAD_GUEST();
	if (site->jumps) {
		pc = jit->cpu->pc;
		op = jit->lookup[pc];
	} else {
		op = site->next;
	}
	GO();

	// --- Jumps

#define BRANCH(name, condition) \
L_##name: \
	FOLLOW((condition) ? op + 2 : op + 1);
	BRANCH(BPL, !(nz & 0x180))
	BRANCH(BMI, nz & 0x180)
	BRANCH(BVC, !(v & 0x80))
	BRANCH(BVS, v & 0x80)
	BRANCH(BCC, !c)
	BRANCH(BCS, c)
	BRANCH(BNE, nz & 0xFF)
	BRANCH(BEQ, !(nz & 0xFF))

// The stack pointer must be in the stack page's plain part: a is its lowest place, and in bits 16 up
// how much higher it may be
#define STACK_CHECK() do { \
	if (RARE(s - (op->a & 0xFFFF) > op->a >> 16)) { \
		goto stepAway; \
	} \
} while (0)
#define STACK ((uint8_t*) jit->stackHost + 0x100)
// A byte written where a block was made from. When it is this block, it stops at the end of the
// instruction. t is up to date.
#define CODE_WRITE(address, value) do { \
	if (jitHelperWrite(jit, (address) | (uint32_t) (value) << 16, site->block)) { \
		jit->deadline += (uint64_t) (int64_t) t; \
		t = 0; \
	} \
} while (0)
#define PUSH(value) do { \
	uint32_t const byte = (value); \
	if (RARE(map[0x100 + s])) { \
		site = SITE(op); \
		t += op->ticks; \
		CODE_WRITE(0x100 + s, byte); \
		op = site->spend - 1; \
	} else { \
		STACK[s] = (uint8_t) byte; \
	} \
	s = (uint8_t) (s - 1); \
} while (0)
#define PUSH_BACK() do { \
	uint32_t const below = (uint8_t) (s - 1); \
	if (RARE(map[0x100 + s] | map[0x100 + below])) { \
		goto callWrites; \
	} \
	STACK[s] = (uint8_t) (op->operand >> 8); \
	STACK[below] = (uint8_t) op->operand; \
	s = (uint8_t) (s - 2); \
} while (0)

L_JSR:
	// The jump after it is part of it
	STACK_CHECK();
	PUSH_BACK();
	FOLLOW(op + 1);
L_JSR_PUSH:
	STACK_CHECK();
	PUSH_BACK();
	NEXT();
callWrites:
	site = SITE(op);
	t += op->ticks;
	for (int i = 0; i < 2; i++) {
		uint32_t const byte = i ? op->operand & 0xFF : op->operand >> 8;
		if (map[0x100 + s]) {
			CODE_WRITE(0x100 + s, byte);
		} else {
			STACK[s] = (uint8_t) byte;
		}
		s = (uint8_t) (s - 1);
	}
	op = site->spend;
	GO();
L_RTS:
	STACK_CHECK();
	site = SITE(op);
	s = (uint8_t) (s + 1);
	pc = STACK[s];
	s = (uint8_t) (s + 1);
	pc = (uint16_t) ((pc | (uint32_t) STACK[s] << 8) + 1);
toPc:
	t += op->ticks + site->ioBefore;
	jit->lastPc = site->self;
	if (RARE(t >= 0)) {
		DUE(pc | (uint32_t) op->operand << 16);
	}
	if (op->operand && (pc & (uint32_t) jit->io.mask)) {
		t -= jit->io.saving;
	}
	op = jit->lookup[pc];
	GO();
L_JUMP_VAR:
	// To the address at a
	site = SITE(op);
	pc = *(const uint8_t*) op->a | (uint32_t) ((const uint8_t*) op->a)[1] << 8;
	goto toPc;

	// --- Addresses

L_EA:
	ea = op->operand;
	extra = 0;
	NEXT();
L_EA_ZPX:
	ea = (uint8_t) (op->operand + x);
	extra = 0;
	NEXT();
L_EA_ZPY:
	ea = (uint8_t) (op->operand + y);
	extra = 0;
	NEXT();
L_EA_X:
	{
		uint32_t const from = op->operand;
		ea = from + x;
		extra = (from ^ ea) & 0x1FF00 ? SITE(op)->cross : 0;
	}
	NEXT();
L_EA_Y:
	{
		uint32_t const from = op->operand;
		ea = from + y;
		extra = (from ^ ea) & 0x1FF00 ? SITE(op)->cross : 0;
	}
	NEXT();
// A pointer in the zero page, which must be in its plain part
#define POINTER(at) do { \
	uint32_t const where = (at); \
	if (RARE(jit->zpLow && (where < jit->zpLow || where == 0xFF))) { \
		goto stepAway; \
	} \
	ea = zp[where] | (uint32_t) zp[(uint8_t) (where + 1)] << 8; \
	extra = 0; \
} while (0)
#define POINTER_Y(at) do { \
	uint32_t const pointer = (at); \
	uint32_t const from = zp[pointer] | (uint32_t) zp[(uint8_t) (pointer + 1)] << 8; \
	ea = from + y; \
	extra = 0; \
	if ((from ^ ea) & 0x1FF00) { \
		if (jit->mapped && loudDummy(jit, ea)) { \
			goto stepAway; \
		} \
		extra = SITE(op)->cross; \
	} \
} while (0)
L_EA_IZX:
	POINTER((uint8_t) (op->operand + x));
	NEXT();
L_EA_IZP:
	POINTER(op->operand);
	NEXT();
L_EA_IZY:
	POINTER_Y(op->operand);
	NEXT();
	// The same from an operand read as it runs
#define VAR8() (*(const uint8_t*) op->a)
#define VAR16() (*(const uint8_t*) op->a | (uint32_t) ((const uint8_t*) op->a)[1] << 8)
L_VAR8:
	ea = VAR8();
	extra = 0;
	NEXT();
L_VAR16:
	ea = VAR16();
	extra = 0;
	NEXT();
L_VAR_ZPX:
	ea = (uint8_t) (VAR8() + x);
	extra = 0;
	NEXT();
L_VAR_ZPY:
	ea = (uint8_t) (VAR8() + y);
	extra = 0;
	NEXT();
L_VAR_X:
	{
		uint32_t const from = VAR16();
		ea = from + x;
		extra = (from ^ ea) & 0x1FF00 ? SITE(op)->cross : 0;
	}
	NEXT();
L_VAR_Y:
	{
		uint32_t const from = VAR16();
		ea = from + y;
		extra = (from ^ ea) & 0x1FF00 ? SITE(op)->cross : 0;
	}
	NEXT();
L_VAR_IZX:
	POINTER((uint8_t) (VAR8() + x));
	NEXT();
L_VAR_IZP:
	POINTER(VAR8());
	NEXT();
L_VAR_IZY:
	POINTER_Y(VAR8());
	NEXT();

	// --- Reads: the byte into m, then what is done with it

// The console's read for ea; the careful operations go on, as it may have moved the deadline
#define IO_READ() do { \
	site = SITE(op); \
	if (!site->io) { \
		goto stepAway; \
	} \
	t += op->ticks + extra; \
	m = jitHelperIoRead(jit, (ea & 0xFFFF) | (uint32_t) site->busBefore << 16, (uint32_t) site->ioBefore, t); \
	t = ioTicks(jit); \
	op = site->spend - 1; \
} while (0)
#define AT_ZERO_PAGE(index) zp[(uint8_t) (op->operand + (index))]
#define CROSS(index) do { \
	if ((op->operand & 0xFF) + (index) > 0xFF) { \
		t += SITE(op)->cross; \
	} \
} while (0)
#define GET_IMM() m = (uint32_t) op->a
#define GET_HOST() m = *(const uint8_t*) op->a
#define GET_ZPX() m = AT_ZERO_PAGE(x)
#define GET_ZPY() m = AT_ZERO_PAGE(y)
#define GET_ABX() do { m = ((const uint8_t*) op->a)[x]; CROSS(x); } while (0)
#define GET_ABY() do { m = ((const uint8_t*) op->a)[y]; CROSS(y); } while (0)
#define FROM_RAM(top) do { \
	if (RARE(ea >= (top))) { \
		IO_READ(); \
	} else { \
		t += extra; \
		m = zp[ea]; \
	} \
} while (0)
#define FROM_MAP() do { \
	ea &= 0xFFFF; \
	uintptr_t const base = jit->rmap[ea >> JIT_CHUNK_SHIFT]; \
	if (RARE(!base)) { \
		IO_READ(); \
	} else { \
		t += extra; \
		m = *(const uint8_t*) (base + ea); \
	} \
} while (0)
// a: where the pointer is
#define POINTED_Y() do { \
	uint32_t const from = *(const uint8_t*) op->a | (uint32_t) ((const uint8_t*) op->a)[1] << 8; \
	ea = from + y; \
	extra = (from ^ ea) & 0x1FF00 ? SITE(op)->cross : 0; \
} while (0)
#define POINTED_Y_MAP() do { \
	uint32_t const from = *(const uint8_t*) op->a | (uint32_t) ((const uint8_t*) op->a)[1] << 8; \
	ea = from + y; \
	extra = 0; \
	if ((from ^ ea) & 0x1FF00) { \
		if (RARE(loudDummy(jit, ea))) { \
			goto stepAway; \
		} \
		extra = SITE(op)->cross; \
	} \
} while (0)
#define GET_IZYRAM() do { POINTED_Y(); FROM_RAM(jit->io.ramTop); } while (0)
#define GET_IZYMAP() do { POINTED_Y_MAP(); FROM_MAP(); } while (0)
#define GET_RAM() FROM_RAM(op->a)
#define GET_MAP() FROM_MAP()
// Always an I/O register; what comes after it knows
#define GET_IO() do { \
	const struct Op* const here = op; \
	ea = op->operand; \
	extra = 0; \
	IO_READ(); \
	op = here; \
} while (0)

#define DO_LDA() a = nz = m
#define DO_LDX() x = nz = m
#define DO_LDY() y = nz = m
#define DO_ORA() a = nz = a | m
#define DO_AND() a = nz = a & m
#define DO_EOR() a = nz = a ^ m
#define DO_ADC() do { \
	uint32_t const sum = a + m + c; \
	v = ~(a ^ m) & (a ^ sum); \
	c = sum >> 8; \
	a = nz = (uint8_t) sum; \
} while (0)
#define DO_SBC() do { \
	m ^= 0xFF; \
	DO_ADC(); \
} while (0)
#define DO_CMP() do { c = a >= m; nz = (uint8_t) (a - m); } while (0)
#define DO_CPX() do { c = x >= m; nz = (uint8_t) (x - m); } while (0)
#define DO_CPY() do { c = y >= m; nz = (uint8_t) (y - m); } while (0)
#define DO_BIT() do { v = m << 1; nz = (m & a) | (m & 0x80) << 1; } while (0)

// Decimal mode is the interpreter's
#define NO_CHECK()
#define DECIMAL() do { \
	if (RARE(p & FLAG_D)) { \
		goto stepAway; \
	} \
} while (0)
#define FIRST_LDA NO_CHECK
#define FIRST_LDX NO_CHECK
#define FIRST_LDY NO_CHECK
#define FIRST_ORA NO_CHECK
#define FIRST_AND NO_CHECK
#define FIRST_EOR NO_CHECK
#define FIRST_ADC DECIMAL
#define FIRST_SBC DECIMAL
#define FIRST_CMP NO_CHECK
#define FIRST_CPX NO_CHECK
#define FIRST_CPY NO_CHECK
#define FIRST_BIT NO_CHECK

#define READ(kind, mode) \
L_##kind##_##mode: \
	{ \
		uint32_t m; \
		FIRST_##kind(); \
		GET_##mode(); \
		DO_##kind(); \
		NEXT(); \
	}
#define READS(mode) READ_KINDS(READ, mode)
	READ_MODES(READS)

	// --- Stores: m to ea

#define IO_WRITE() do { \
	site = SITE(op); \
	if (!site->io) { \
		goto stepAway; \
	} \
	t += op->ticks + extra; \
	jitHelperIoWrite(jit, (ea & 0xFFFF) | m << 16 | (uint32_t) site->busBefore << 24, (uint32_t) site->ioBefore, t); \
	t = ioTicks(jit); \
	op = site->spend - 1; \
} while (0)
// To plain memory at host
#define PUT(host) do { \
	if (RARE(map[ea])) { \
		site = SITE(op); \
		t += op->ticks; \
		CODE_WRITE(ea, m); \
		op = site->spend - 1; \
	} else { \
		*(uint8_t*) (host) = (uint8_t) m; \
	} \
} while (0)
#define PUT_HOST() do { ea = op->operand; PUT(op->a); } while (0)
#define PUT_ZPX() do { ea = (uint8_t) (op->operand + x); PUT(zp + ea); } while (0)
#define PUT_ZPY() do { ea = (uint8_t) (op->operand + y); PUT(zp + ea); } while (0)
#define PUT_ABX() do { ea = op->operand + x; PUT(op->a + x); } while (0)
#define PUT_ABY() do { ea = op->operand + y; PUT(op->a + y); } while (0)
#define TO_RAM(top) do { \
	if (RARE(ea >= (top))) { \
		IO_WRITE(); \
	} else { \
		t += extra; \
		PUT(zp + ea); \
	} \
} while (0)
#define TO_MAP() do { \
	ea &= 0xFFFF; \
	uintptr_t const base = jit->wmap[ea >> JIT_CHUNK_SHIFT]; \
	if (RARE(!base)) { \
		IO_WRITE(); \
	} else { \
		t += extra; \
		PUT(base + ea); \
	} \
} while (0)
#define PUT_IZYRAM() do { POINTED_Y(); TO_RAM(jit->io.ramTop); } while (0)
#define PUT_IZYMAP() do { POINTED_Y_MAP(); TO_MAP(); } while (0)
#define PUT_RAM() TO_RAM(op->a)
#define PUT_MAP() TO_MAP()
#define PUT_IO() do { \
	const struct Op* const here = op; \
	ea = op->operand; \
	extra = 0; \
	IO_WRITE(); \
	op = here; \
} while (0)

#define FROM_STA a
#define FROM_STX x
#define FROM_STY y
#define FROM_STZ 0
#define STORE(kind, mode) \
L_##kind##_##mode: \
	{ \
		uint32_t const m = FROM_##kind; \
		PUT_##mode(); \
		NEXT(); \
	}
#define STORES(mode) STORE_KINDS(STORE, mode)
	STORE_MODES(STORES)

	// --- Memory read, changed and written back

#define DO_ASL() do { c = m >> 7; m = nz = (uint8_t) (m << 1); } while (0)
#define DO_LSR() do { c = m & 1; m = nz = m >> 1; } while (0)
#define DO_ROL() do { uint32_t const in = c; c = m >> 7; m = nz = (uint8_t) (m << 1 | in); } while (0)
#define DO_ROR() do { uint32_t const in = c; c = m & 1; m = nz = m >> 1 | in << 7; } while (0)
#define DO_INC() m = nz = (uint8_t) (m + 1)
#define DO_DEC() m = nz = (uint8_t) (m - 1)
#define WHERE_HOST() do { ea = op->operand; host = (uint8_t*) op->a; } while (0)
#define WHERE_ZPX() do { ea = (uint8_t) (op->operand + x); host = zp + ea; } while (0)
#define WHERE_ABX() do { ea = op->operand + x; host = (uint8_t*) op->a + x; CROSS(x); } while (0)
#define WHERE_RAM() do { \
	if (RARE(ea >= op->a)) { \
		goto stepAway; \
	} \
	t += extra; \
	host = zp + ea; \
} while (0)
#define WHERE_MAP() do { \
	ea &= 0xFFFF; \
	uintptr_t const base = jit->wmap[ea >> JIT_CHUNK_SHIFT]; \
	if (RARE(!base)) { \
		goto stepAway; \
	} \
	t += extra; \
	host = (uint8_t*) (base + ea); \
} while (0)
#define CHANGE(kind, mode) \
L_##kind##_##mode: \
	{ \
		uint8_t* host; \
		WHERE_##mode(); \
		uint32_t m = *host; \
		DO_##kind(); \
		PUT(host); \
		NEXT(); \
	}
#define CHANGES(mode) CHANGE_KINDS(CHANGE, mode)
	CHANGE_MODES(CHANGES)

	// --- Registers and flags

#define PUSHES(name, value) \
L_##name: \
	STACK_CHECK(); \
	PUSH(value); \
	NEXT();
	PUSHES(PHA, a)
	PUSHES(PHX, x)
	PUSHES(PHY, y)
	PUSHES(PHP, STATUS() | FLAG_B | FLAG_U)
#define PULLS(name, reg) \
L_##name: \
	STACK_CHECK(); \
	s = (uint8_t) (s + 1); \
	reg = nz = STACK[s]; \
	NEXT();
	PULLS(PLA, a)
	PULLS(PLX, x)
	PULLS(PLY, y)
#define SIMPLE(name, what) \
L_##name: \
	what; \
	NEXT();
	SIMPLE(TAX, x = nz = a)
	SIMPLE(TAY, y = nz = a)
	SIMPLE(TXA, a = nz = x)
	SIMPLE(TYA, a = nz = y)
	SIMPLE(TSX, x = nz = s)
	SIMPLE(TXS, s = x)
	SIMPLE(INX, x = nz = (uint8_t) (x + 1))
	SIMPLE(INY, y = nz = (uint8_t) (y + 1))
	SIMPLE(DEX, x = nz = (uint8_t) (x - 1))
	SIMPLE(DEY, y = nz = (uint8_t) (y - 1))
#define ON_A(name, what) \
L_##name: \
	{ \
		uint32_t m = a; \
		what(); \
		a = m; \
	} \
	NEXT();
	ON_A(ASL_A, DO_ASL)
	ON_A(LSR_A, DO_LSR)
	ON_A(ROL_A, DO_ROL)
	ON_A(ROR_A, DO_ROR)
	ON_A(INC_A, DO_INC)
	ON_A(DEC_A, DO_DEC)
	SIMPLE(CLC, c = 0)
	SIMPLE(SEC, c = 1)
	SIMPLE(CLV, v = 0)
	SIMPLE(CLD, p &= ~(uint32_t) FLAG_D)
	SIMPLE(SED, p |= FLAG_D)
}

static const void* label[OP_COUNT];

void backendPatch(uint8_t* site, const void* target) {
	memcpy(site, &target, sizeof(target));
}

int backendEnter(struct Jit* jit, void* entry) {
	return run(jit, entry, NULL);
}

// --- Making a block

struct Compiler {
	struct Jit* jit;
	struct Block* block;
	struct Site* sites;
	struct Op* next;
	struct Op* end;
	bool careful;
	// Ticks of the quick operations since they were last counted
	int ticks;
	bool fits;
};

static uint32_t placeOf(const struct Compiler* c, const void* at) {
	return (uint32_t) ((const uint8_t*) at - c->jit->code);
}

static struct Op* emit(struct Compiler* c, int op, uintptr_t a, unsigned operand, int ticks, uint32_t site) {
	if (c->next >= c->end || ticks != (int16_t) ticks) {
		c->fits = false;
		return c->end - 1;
	}
	*c->next = (struct Op) { .run = label[op], .a = a, .operand = (uint16_t) operand, .ticks = (int16_t) ticks, .site = site };
	return c->next++;
}

static uintptr_t hostOf(const struct Jit* jit, uint16_t address, bool write) {
	return (jit->mapped ? (write ? jit->wmap : jit->rmap)[address >> JIT_CHUNK_SHIFT] : (uintptr_t) jit->io.ram) + address;
}

// The ticks the fetch saving gives back at target
static int saved(const struct Jit* jit, bool open, uint16_t target) {
	return open && (target & jit->io.mask) ? jit->io.saving : 0;
}

static bool jumps(const struct Inst* in) {
	return in->kind == K_BRANCH || in->kind == K_JMP || in->kind == K_JSR || in->kind == K_RTS;
}

static uint32_t lastOf(const struct Jit* jit, const struct Inst* in) {
	return jit->io.bus && in->kind != K_STEP && in->kind != K_STEP_JUMP ? in->pc : LAST_NONE;
}

// The operation that works out the address of in's data, for the RAM and MAP modes
static void emitAddress(struct Compiler* c, const struct Inst* in, uint32_t site) {
	static const uint8_t fixed[] = {
		[M_ZP] = OP_EA - OP_EA, [M_ABS] = OP_EA - OP_EA, [M_ZPX] = OP_EA_ZPX - OP_EA, [M_ZPY] = OP_EA_ZPY - OP_EA,
		[M_ABX] = OP_EA_X - OP_EA, [M_ABY] = OP_EA_Y - OP_EA, [M_IZX] = OP_EA_IZX - OP_EA, [M_IZP] = OP_EA_IZP - OP_EA,
		[M_IZY] = OP_EA_IZY - OP_EA,
	};
	static const uint8_t var[] = {
		[M_ZP] = OP_VAR8 - OP_EA, [M_ABS] = OP_VAR16 - OP_EA, [M_ZPX] = OP_VAR_ZPX - OP_EA, [M_ZPY] = OP_VAR_ZPY - OP_EA,
		[M_ABX] = OP_VAR_X - OP_EA, [M_ABY] = OP_VAR_Y - OP_EA, [M_IZX] = OP_VAR_IZX - OP_EA, [M_IZP] = OP_VAR_IZP - OP_EA,
		[M_IZY] = OP_VAR_IZY - OP_EA,
	};
	uintptr_t at = in->var ? hostOf(c->jit, (uint16_t) (in->pc + 1), false) : 0;
	emit(c, OP_EA + (in->var ? var : fixed)[in->mode], at, in->operand, c->ticks, site);
}

// How in gets at its data, as one of the READ modes; a is the operation's
static int modeOf(struct Compiler* c, const struct Inst* in, bool write, uint32_t site, uintptr_t* a) {
	const struct Jit* jit = c->jit;
	*a = 0;
	if (in->mode == M_IMM) {
		*a = in->var ? hostOf(jit, (uint16_t) (in->pc + 1), false) : in->operand;
		return in->var ? READ_HOST : READ_IMM;
	}
	if (!in->var) {
		switch (in->mode) {
		case M_ZP:
		case M_ABS:
			if (in->mayIo && !in->banked) {
				return READ_IO;
			}
			if (!in->mayIo) {
				*a = hostOf(jit, in->operand, write);
				return READ_HOST;
			}
			break;
		case M_ZPX:
		case M_ZPY:
			if (!jit->zpLow) {
				return in->mode == M_ZPX ? READ_ZPX : READ_ZPY;
			}
			break;
		case M_ABX:
		case M_ABY:
			// (a store takes the same time carried or not)
			if (!in->mayIo && !(in->kind == K_STORE && in->crossCost)) {
				*a = hostOf(jit, in->operand, write);
				return in->mode == M_ABX ? READ_ABX : READ_ABY;
			}
			break;
		case M_IZY:
			if (in->operand != 0xFF) {
				*a = jit->zpHost + in->operand;
				return jit->mapped ? READ_IZYMAP : READ_IZYRAM;
			}
			break;
		}
	}
	emitAddress(c, in, site);
	*a = jit->mapped ? 0 : jit->io.ramTop;
	return jit->mapped ? READ_MAP : READ_RAM;
}

// The operations of what in does, but for its time and where a jump goes
static void emitBody(struct Compiler* c, const struct Inst* in, uint32_t site) {
	static const uint8_t readKind[] = { [K_ORA] = 3, [K_AND] = 4, [K_EOR] = 5, [K_ADC] = 6, [K_SBC] = 7, [K_BIT] = 11 };
	static const uint8_t storeMode[] = {
		[READ_HOST] = STORE_HOST, [READ_ZPX] = STORE_ZPX, [READ_ZPY] = STORE_ZPY, [READ_ABX] = STORE_ABX,
		[READ_ABY] = STORE_ABY, [READ_IZYRAM] = STORE_IZYRAM, [READ_IZYMAP] = STORE_IZYMAP, [READ_RAM] = STORE_RAM,
		[READ_MAP] = STORE_MAP, [READ_IO] = STORE_IO,
	};
	static const uint8_t changeMode[] = {
		[READ_HOST] = CHANGE_HOST, [READ_ZPX] = CHANGE_ZPX, [READ_ABX] = CHANGE_ABX, [READ_RAM] = CHANGE_RAM,
		[READ_MAP] = CHANGE_MAP,
	};
	static const uint16_t transfer[5][4] = {
		[R_A] = { [R_X] = OP_TAX, [R_Y] = OP_TAY }, [R_X] = { [R_A] = OP_TXA, [R_S] = OP_TXS },
		[R_Y] = { [R_A] = OP_TYA }, [R_S] = { [R_X] = OP_TSX },
	};
	const struct Jit* jit = c->jit;
	uint32_t const low = jit->stackLow;
	uintptr_t a;
	int mode;
	switch (in->kind) {
	case K_STEP:
	case K_STEP_JUMP:
		emit(c, OP_STEP, 0, 0, c->ticks, site);
		break;
	case K_LOAD:
	case K_ORA:
	case K_AND:
	case K_EOR:
	case K_ADC:
	case K_SBC:
	case K_CMP:
	case K_BIT: {
		int kind = in->kind == K_LOAD ? in->reg : in->kind == K_CMP ? 8 + in->reg : readKind[in->kind];
		mode = modeOf(c, in, false, site, &a);
		emit(c, mode * READ_KIND_COUNT + kind, a, in->operand, c->ticks, site);
		break;
	}
	case K_STORE:
		mode = storeMode[modeOf(c, in, true, site, &a)];
		emit(c, OP_STA_HOST + mode * STORE_KIND_COUNT + (in->reg == R_ZERO ? 3 : in->reg), a, in->operand, c->ticks, site);
		break;
	case K_ASL:
	case K_LSR:
	case K_ROL:
	case K_ROR:
	case K_INC:
	case K_DEC:
		if (in->mode == M_IMP) {
			emit(c, (in->kind == K_INC ? OP_INX : OP_DEX) + (in->reg == R_Y), 0, 0, 0, 0);
		} else if (in->mode == M_ACC) {
			emit(c, OP_ASL_A + in->kind - K_ASL, 0, 0, 0, 0);
		} else {
			mode = changeMode[modeOf(c, in, true, site, &a)];
			emit(c, OP_ASL_HOST + mode * CHANGE_KIND_COUNT + in->kind - K_ASL, a, in->operand, c->ticks, site);
		}
		break;
	case K_TRANSFER:
		emit(c, transfer[in->reg][in->dst], 0, 0, 0, 0);
		break;
	case K_CLC:
		emit(c, OP_CLC, 0, 0, 0, 0);
		break;
	case K_SEC:
		emit(c, OP_SEC, 0, 0, 0, 0);
		break;
	case K_CLV:
		emit(c, OP_CLV, 0, 0, 0, 0);
		break;
	case K_CLD:
		emit(c, OP_CLD, 0, 0, 0, 0);
		break;
	case K_SED:
		emit(c, OP_SED, 0, 0, 0, 0);
		break;
	case K_PUSH:
		emit(c, OP_PHA + in->reg, low | (0xFF - low) << 16, 0, c->ticks, site);
		break;
	case K_PHP:
		emit(c, OP_PHP, low | (0xFF - low) << 16, 0, c->ticks, site);
		break;
	case K_PULL:
		// (with all of the page plain, it may wrap)
		emit(c, OP_PLA + in->reg, low | ((low ? 0xFE : 0xFF) - low) << 16, 0, c->ticks, site);
		break;
	case K_JSR:
		emit(c, c->careful || in->var ? OP_JSR_PUSH : OP_JSR, low ? (low + 1) | (0xFF - low - 1) << 16 : 0xFF0000,
			(uint16_t) (in->pc + 2), c->ticks, site);
		break;
	case K_RTS:
		emit(c, OP_RTS, low | ((low ? 0xFD : 0xFF) - low) << 16, in->openOut, c->ticks, site);
		break;
	case K_BRANCH: {
		static const uint8_t condition[4] = { [C_N] = 0, [C_V] = 2, [C_C] = 4, [C_Z] = 6 };
		if (in->cond != C_ALWAYS) {
			emit(c, OP_BPL + condition[in->cond] + in->when, 0, 0, 0, 0);
		}
		break;
	}
	}
}

// Where a block goes on: the jumps after its last instruction
struct Way {
	uint16_t to;
	int cost;
	bool open;
	// The careful operation that jumps there
	struct Op* far;
};

static int waysOut(const struct Inst* last, struct Way* ways) {
	uint16_t const after = (uint16_t) (last->pc + last->len);
	int count = 0;
	switch (last->kind) {
	case K_BRANCH:
		if (last->cond != C_ALWAYS) {
			ways[count++] = (struct Way) { after, last->cost, last->openOut, NULL };
		}
		ways[count++] = (struct Way) { last->operand, last->takenCost, last->takenOpenOut, NULL };
		break;
	case K_JMP:
	case K_JSR:
		if (!last->var) {
			ways[count++] = (struct Way) { last->operand, last->cost, last->openOut, NULL };
		}
		break;
	case K_STEP_JUMP:
	case K_RTS:
		break;
	default:
		// Its own time is counted already
		ways[count++] = (struct Way) { after, 0, last->openOut, NULL };
		break;
	}
	return count;
}

static void emitCareful(struct Compiler* c, const struct Inst* insts, int count, struct Way* ways, int wayCount) {
	const struct Jit* jit = c->jit;
	c->careful = true;
	c->ticks = 0;
	for (int i = 0; i < count; i++) {
		const struct Inst* in = &insts[i];
		struct Site* s = &c->sites[i];
		uint32_t const site = placeOf(c, s);
		bool const step = in->kind == K_STEP || in->kind == K_STEP_JUMP;
		if (i) {
			c->sites[i - 1].next = c->next;
		}
		if (jit->io.stepAtDeadline && !step) {
			emit(c, OP_BEFORE, 0, 0, in->maxCost, site);
		}
		emitBody(c, in, site);
		s->spend = c->next;
		if (in->var && (in->kind == K_JMP || in->kind == K_JSR)) {
			emit(c, OP_JUMP_VAR, hostOf(jit, (uint16_t) (in->pc + 1), false), in->openOut, 0, site);
		} else if (!step && in->kind != K_BRANCH && in->kind != K_JMP && in->kind != K_JSR && in->kind != K_RTS) {
			uint32_t const next = (uint16_t) (in->pc + in->len) | (uint32_t) in->openOut << 16;
			emit(c, OP_SPEND, next, 0, in->cost, site);
		}
	}
	struct Site* last = &c->sites[count - 1];
	uint32_t const site = placeOf(c, last);
	last->next = c->next;
	struct Op* jump[2] = { NULL, NULL };
	if (wayCount == 2) {
		// A branch looks at the two after it
		jump[0] = emit(c, OP_LINK, 0, 0, 0, last->self);
		jump[1] = emit(c, OP_LINK, 0, 0, 0, last->self);
	} else {
		last->spend = jumps(&insts[count - 1]) && wayCount ? c->next : last->spend;
	}
	for (int w = 0; w < wayCount; w++) {
		if (jump[w]) {
			jump[w]->a = (uintptr_t) c->next;
		}
		if (ways[w].cost) {
			emit(c, OP_SPEND, ways[w].to | (uint32_t) ways[w].open << 16, 0, ways[w].cost, site);
		}
		ways[w].far = emit(c, OP_LINK_FAR, 0, 0, -saved(jit, ways[w].open, ways[w].to), 0);
	}
}

static void emitQuick(struct Compiler* c, const struct Inst* insts, int count, const struct Way* ways, int wayCount, const struct Op* careful) {
	const struct Jit* jit = c->jit;
	c->careful = false;
	c->ticks = 0;
	// The most ticks up to the next place they are counted, for the operation that began the stretch
	int most = 0;
	struct Op* start = emit(c, OP_ENTER, (uintptr_t) careful, 0, 0, 0);
	bool resumed = false;
	for (int i = 0; i < count; i++) {
		const struct Inst* in = &insts[i];
		const struct Site* s = &c->sites[i];
		uint32_t const site = placeOf(c, s);
		if (in->kind != K_STEP && in->kind != K_STEP_JUMP) {
			most += in->maxCost;
		}
		emitBody(c, in, site);
		if (in->var && (in->kind == K_JMP || in->kind == K_JSR)) {
			emit(c, OP_JUMP_VAR, hostOf(jit, (uint16_t) (in->pc + 1), false), in->openOut, c->ticks, site);
		}
		if (in->kind == K_STEP || in->io) {
			bool const fixed = in->kind == K_STEP || (!in->banked && !in->var && in->mayIo && (in->mode == M_ZP || in->mode == M_ABS));
			if (fixed) {
				if (resumed) {
					start->site = (uint32_t) most;
				} else {
					start->ticks = (int16_t) most;
				}
				int const cost = in->kind == K_STEP ? 0 : in->cost;
				start = emit(c, OP_RESUME, (uintptr_t) (in->kind == K_STEP ? s->next : s->spend), 0, cost, 0);
				resumed = true;
				most = cost;
				c->ticks = 0;
				continue;
			}
		}
		if (!jumps(in)) {
			c->ticks += in->cost;
		}
	}
	if (resumed) {
		start->site = (uint32_t) most;
	} else {
		start->ticks = (int16_t) most;
		c->fits = c->fits && most <= INT16_MAX;
	}
	struct Op* links[2];
	for (int w = 0; w < wayCount; w++) {
		int const ticks = c->ticks + ways[w].cost - saved(jit, ways[w].open, ways[w].to);
		links[w] = emit(c, OP_LINK, 0, 0, ticks, c->sites[count - 1].self);
		if (ways[w].far) {
			ways[w].far->a = (uintptr_t) links[w];
		}
	}
	for (int w = 0; w < wayCount; w++) {
		struct Link* link = &c->block->links[c->block->linkCount++];
		struct Op* stub = emit(c, OP_UNLINKED, (uintptr_t) link, ways[w].to, 0, 0);
		link->site = (uint8_t*) &links[w]->a;
		link->stub = (uint8_t*) stub;
		link->target = ways[w].to;
		link->from = c->block;
		links[w]->a = (uintptr_t) stub;
	}
}

bool backendCompile(struct Jit* jit, struct Block* block, const struct Inst* insts, int count) {
	struct Compiler c = { .jit = jit, .block = block, .fits = true };
	uintptr_t const align = _Alignof(struct Site) - 1;
	c.sites = (struct Site*) (((uintptr_t) jit->codeNext + align) & ~align);
	c.next = (struct Op*) (void*) (c.sites + count);
	c.end = c.next + (jit->codeEnd - (uint8_t*) (void*) c.next) / (ptrdiff_t) sizeof(struct Op);
	bool open = false;
	for (int i = 0; i < count; i++) {
		const struct Inst* in = &insts[i];
		bool const away = jumps(in) || in->kind == K_STEP_JUMP;
		c.sites[i] = (struct Site) {
			.packed = in->pc | (uint32_t) open << 16 | (uint32_t) (!away && in->openOut) << 17,
			.before = i ? lastOf(jit, &insts[i - 1]) : LAST_KEEP,
			.self = lastOf(jit, in),
			.ioBefore = jumps(in) ? in->cost : in->cost - jit->io.accessTicks,
			.cross = in->crossCost,
			.block = block,
			.busBefore = in->busBefore,
			.io = in->io,
			.jumps = away,
		};
		open = in->openOut;
	}
	struct Way ways[2];
	int const wayCount = waysOut(&insts[count - 1], ways);
	const struct Op* careful = c.next;
	emitCareful(&c, insts, count, ways, wayCount);
	block->entry = c.next;
	if (block->checked) {
		unsigned const first = block->pc >> JIT_CHUNK_SHIFT, last = (block->end - 1) >> JIT_CHUNK_SHIFT;
		emit(&c, OP_ENTER_MAP, block->mapFirst, first, (int16_t) block->pc, placeOf(&c, block->entry));
		if (last != first) {
			emit(&c, OP_ENTER_MAP, block->mapLast, last, (int16_t) block->pc, placeOf(&c, block->entry));
		}
	}
	emitQuick(&c, insts, count, ways, wayCount, careful);
	if (c.fits) {
		jit->codeNext = (uint8_t*) (void*) c.next;
	}
	return c.fits;
}

bool backendInit(struct Jit* jit) {
	run(NULL, NULL, label);
	struct Op* miss = (struct Op*) (void*) jit->codeNext;
	*miss = (struct Op) { .run = label[OP_MISS] };
	jit->missRoutine = miss;
	jit->codeNext = (uint8_t*) (void*) (miss + 1);
	return true;
}
