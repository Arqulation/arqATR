/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cpu/jit-compile.h"
#include "cpu/trace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

// Blocks of 6502 code compiled to the host's: decoding, what each instruction costs, the blocks and
// their links, and the loop that runs them. The host code comes from the backend.

static bool wanted(const struct M6502* c) {
	return c->nmi || (c->irq && !(c->p & FLAG_I));
}

// Whether the interpreter has an interrupt to take, or a state compiled code doesn't keep
static bool busy(const struct M6502* c) {
	return c->intPrev || c->intNow || wanted(c) || c->jammed || c->waiting;
}

// --- Decoding

static void op(struct Inst* in, int kind, int mode, int reg) {
	in->kind = kind;
	in->mode = mode;
	in->reg = reg;
}

static void branch(struct Inst* in, int cond, bool when) {
	op(in, K_BRANCH, M_REL, 0);
	in->cond = cond;
	in->when = when;
}

// The kind, mode and register of the opcode, as far as compiled code goes
static void decodeOp(struct Inst* in, int cmos) {
	static const uint8_t aluMode[8] = { M_IZX, M_ZP, M_IMM, M_ABS, M_IZY, M_ZPX, M_ABY, M_ABX };
	static const uint8_t aluKind[8] = { K_ORA, K_AND, K_EOR, K_ADC, K_STORE, K_LOAD, K_CMP, K_SBC };
	static const uint8_t shiftKind[8] = { K_ASL, K_ROL, K_LSR, K_ROR, 0, 0, K_DEC, K_INC };
	uint8_t o = in->opcode;
	op(in, K_STEP, M_IMP, 0);
	if ((o & 3) == 1) {
		if (o != 0x89) {
			op(in, aluKind[o >> 5], aluMode[(o >> 2) & 7], R_A);
		}
		return;
	}
	if (cmos && (o & 0x1F) == 0x12) {
		op(in, aluKind[o >> 5], M_IZP, R_A);
		return;
	}
	if ((o & 3) == 2 && shiftKind[o >> 5]) {
		switch ((o >> 2) & 7) {
		case 1:
			op(in, shiftKind[o >> 5], M_ZP, 0);
			return;
		case 2:
			if (o < 0x80) {
				op(in, shiftKind[o >> 5], M_ACC, R_A);
				return;
			}
			break;
		case 3:
			op(in, shiftKind[o >> 5], M_ABS, 0);
			return;
		case 5:
			op(in, shiftKind[o >> 5], M_ZPX, 0);
			return;
		case 7:
			op(in, shiftKind[o >> 5], M_ABX, 0);
			return;
		}
	}
	switch (o) {
	case 0x86: op(in, K_STORE, M_ZP, R_X); break;
	case 0x8E: op(in, K_STORE, M_ABS, R_X); break;
	case 0x96: op(in, K_STORE, M_ZPY, R_X); break;
	case 0x84: op(in, K_STORE, M_ZP, R_Y); break;
	case 0x8C: op(in, K_STORE, M_ABS, R_Y); break;
	case 0x94: op(in, K_STORE, M_ZPX, R_Y); break;
	case 0xA2: op(in, K_LOAD, M_IMM, R_X); break;
	case 0xA6: op(in, K_LOAD, M_ZP, R_X); break;
	case 0xAE: op(in, K_LOAD, M_ABS, R_X); break;
	case 0xB6: op(in, K_LOAD, M_ZPY, R_X); break;
	case 0xBE: op(in, K_LOAD, M_ABY, R_X); break;
	case 0xA0: op(in, K_LOAD, M_IMM, R_Y); break;
	case 0xA4: op(in, K_LOAD, M_ZP, R_Y); break;
	case 0xAC: op(in, K_LOAD, M_ABS, R_Y); break;
	case 0xB4: op(in, K_LOAD, M_ZPX, R_Y); break;
	case 0xBC: op(in, K_LOAD, M_ABX, R_Y); break;
	case 0xE0: op(in, K_CMP, M_IMM, R_X); break;
	case 0xE4: op(in, K_CMP, M_ZP, R_X); break;
	case 0xEC: op(in, K_CMP, M_ABS, R_X); break;
	case 0xC0: op(in, K_CMP, M_IMM, R_Y); break;
	case 0xC4: op(in, K_CMP, M_ZP, R_Y); break;
	case 0xCC: op(in, K_CMP, M_ABS, R_Y); break;
	case 0x24: op(in, K_BIT, M_ZP, 0); break;
	case 0x2C: op(in, K_BIT, M_ABS, 0); break;
	case 0xAA: op(in, K_TRANSFER, M_IMP, R_A); in->dst = R_X; break;
	case 0xA8: op(in, K_TRANSFER, M_IMP, R_A); in->dst = R_Y; break;
	case 0x8A: op(in, K_TRANSFER, M_IMP, R_X); in->dst = R_A; break;
	case 0x98: op(in, K_TRANSFER, M_IMP, R_Y); in->dst = R_A; break;
	case 0xBA: op(in, K_TRANSFER, M_IMP, R_S); in->dst = R_X; break;
	case 0x9A: op(in, K_TRANSFER, M_IMP, R_X); in->dst = R_S; break;
	case 0xE8: op(in, K_INC, M_IMP, R_X); break;
	case 0xC8: op(in, K_INC, M_IMP, R_Y); break;
	case 0xCA: op(in, K_DEC, M_IMP, R_X); break;
	case 0x88: op(in, K_DEC, M_IMP, R_Y); break;
	case 0x18: op(in, K_CLC, M_IMP, 0); break;
	case 0x38: op(in, K_SEC, M_IMP, 0); break;
	case 0xB8: op(in, K_CLV, M_IMP, 0); break;
	case 0xD8: op(in, K_CLD, M_IMP, 0); break;
	case 0xF8: op(in, K_SED, M_IMP, 0); break;
	case 0x48: op(in, K_PUSH, M_IMP, R_A); break;
	case 0x68: op(in, K_PULL, M_IMP, R_A); break;
	case 0x08: op(in, K_PHP, M_IMP, 0); break;
	case 0x10: branch(in, C_N, false); break;
	case 0x30: branch(in, C_N, true); break;
	case 0x50: branch(in, C_V, false); break;
	case 0x70: branch(in, C_V, true); break;
	case 0x90: branch(in, C_C, false); break;
	case 0xB0: branch(in, C_C, true); break;
	case 0xD0: branch(in, C_Z, false); break;
	case 0xF0: branch(in, C_Z, true); break;
	case 0x4C: op(in, K_JMP, M_ABS, 0); break;
	case 0x20: op(in, K_JSR, M_ABS, 0); break;
	case 0x60: op(in, K_RTS, M_IMP, 0); break;
	case 0xEA: op(in, K_NOP, M_IMP, 0); break;
	case 0x00:
	case 0x40:
	case 0x6C:
		op(in, K_STEP_JUMP, M_IMP, 0);
		break;
	}
	if (!cmos) {
		return;
	}
	switch (o) {
	case 0x1A: op(in, K_INC, M_ACC, R_A); break;
	case 0x3A: op(in, K_DEC, M_ACC, R_A); break;
	case 0x34: op(in, K_BIT, M_ZPX, 0); break;
	case 0x3C: op(in, K_BIT, M_ABX, 0); break;
	case 0x64: op(in, K_STORE, M_ZP, R_ZERO); break;
	case 0x74: op(in, K_STORE, M_ZPX, R_ZERO); break;
	case 0x9C: op(in, K_STORE, M_ABS, R_ZERO); break;
	case 0x9E: op(in, K_STORE, M_ABX, R_ZERO); break;
	case 0xDA: op(in, K_PUSH, M_IMP, R_X); break;
	case 0xFA: op(in, K_PULL, M_IMP, R_X); break;
	case 0x5A: op(in, K_PUSH, M_IMP, R_Y); break;
	case 0x7A: op(in, K_PULL, M_IMP, R_Y); break;
	case 0x80: branch(in, C_ALWAYS, true); break;
	case 0x7C: op(in, K_STEP_JUMP, M_IMP, 0); break;
	}
}

// The ticks the traced accesses take, from a fetch saving known or not
static int traceCost(const struct Jit* jit, const struct Trace* t, bool open, bool* openOut) {
	int ticks = 0;
	for (int k = 0; k < t->count && k < TRACE_MAX; k++) {
		bool fetch = !t->write[k] && t->fetch[k];
		ticks += jit->io.accessTicks;
		if (fetch && open && (t->address[k] & jit->io.mask)) {
			ticks -= jit->io.saving;
		}
		open = fetch;
	}
	*openOut = open;
	return ticks;
}

static void traceFrom(const struct Jit* jit, struct Trace* t, const uint8_t* bytes, uint16_t pc, uint8_t index, uint8_t p) {
	memset(t, 0, sizeof(*t));
	t->bytes = bytes;
	t->cpu.pc = pc;
	t->cpu.s = 0xFF;
	t->cpu.x = t->cpu.y = index;
	t->cpu.p = p;
	t->data = index;
	traceRun(t, jit->io.cmos);
}

// Whether the traced instruction's last access is its data, and the only one that isn't to its own
// bytes or (through a pointer) the zero page: nothing else it does can reach an I/O register
static bool dataLast(const struct Inst* in, const struct Trace* t) {
	if (!t->count || t->count > TRACE_MAX) {
		return false;
	}
	int outside = 0;
	for (int k = 0; k < t->count; k++) {
		outside += (uint16_t) (t->address[k] - in->pc) >= 3;
	}
	int last = t->count - 1;
	int pointer = in->mode == M_IZX || in->mode == M_IZY || in->mode == M_IZP ? 2 : 0;
	return outside == 1 + pointer && (uint16_t) (t->address[last] - in->pc) >= 3 && t->write[last] == (in->kind == K_STORE);
}

// The flags that make a branch go its way
static uint8_t branchFlags(const struct Inst* in, bool taken) {
	static const uint8_t flag[4] = { FLAG_N, FLAG_V, FLAG_C, FLAG_Z };
	if (in->cond == C_ALWAYS) {
		return FLAG_U;
	}
	return FLAG_U | (taken == in->when ? flag[in->cond] : 0);
}

// Decodes the instruction at pc, counting its ticks from the fetch saving known at its start.
static void decode(const struct Jit* jit, uint16_t pc, bool open, struct Inst* in) {
	const uint8_t* ram = jit->io.ram;
	uint8_t bytes[3] = { ram[pc], ram[(uint16_t) (pc + 1)], ram[(uint16_t) (pc + 2)] };
	memset(in, 0, sizeof(*in));
	in->pc = pc;
	in->opcode = bytes[0];
	decodeOp(in, jit->io.cmos);
	struct Trace t;
	bool taken = in->kind == K_BRANCH && in->cond == C_ALWAYS;
	traceFrom(jit, &t, bytes, pc, 0, in->kind == K_BRANCH ? branchFlags(in, taken) : FLAG_U);
	in->len = (uint8_t) (t.cpu.pc - pc);
	in->cost = traceCost(jit, &t, open, &in->openOut);
	if (t.cpu.jammed && in->kind == K_STEP) {
		in->kind = K_STEP_JUMP;
	}
	if (t.count > TRACE_MAX) {
		in->kind = K_STEP_JUMP;
	}
	switch (in->mode) {
	case M_IMM:
	case M_ZP:
	case M_ZPX:
	case M_ZPY:
	case M_IZX:
	case M_IZY:
	case M_IZP:
		in->operand = bytes[1];
		break;
	case M_ABS:
	case M_ABX:
	case M_ABY:
		in->operand = bytes[1] | bytes[2] << 8;
		break;
	case M_REL:
		in->len = 2;
		in->operand = (uint16_t) (pc + 2 + (int8_t) bytes[1]);
		break;
	}
	if (in->kind == K_BRANCH) {
		struct Trace other;
		traceFrom(jit, &other, bytes, pc, 0, branchFlags(in, true));
		in->takenCost = traceCost(jit, &other, open, &in->takenOpenOut);
	}
	// An operand the game keeps rewriting is read as the instruction runs (a branch's goes to the
	// interpreter)
	if (in->kind != K_STEP && in->kind != K_STEP_JUMP && in->mode != M_IMP && in->mode != M_ACC) {
		in->var = jit->smc[(uint16_t) (pc + 1)] >= SMC_LIMIT ||
			(in->mode >= M_ABS && in->mode <= M_ABY && jit->smc[(uint16_t) (pc + 2)] >= SMC_LIMIT);
		if (in->var && in->mode == M_REL) {
			in->kind = K_STEP_JUMP;
			in->var = false;
		}
	}
	switch (in->kind) {
	case K_LOAD:
	case K_STORE:
	case K_ORA:
	case K_AND:
	case K_EOR:
	case K_ADC:
	case K_SBC:
	case K_CMP:
	case K_BIT:
		in->io = jit->io.read && jit->io.write && in->mode >= M_ABS && in->mode <= M_IZP && dataLast(in, &t);
		break;
	}
	if (in->mode == M_ABX || in->mode == M_ABY || in->mode == M_IZY) {
		struct Trace cross;
		bool ignored;
		uint8_t carried[3] = { bytes[0], in->var ? 0xFF : bytes[1], bytes[2] };
		traceFrom(jit, &cross, carried, pc, 0xFF, FLAG_U);
		in->crossCost = traceCost(jit, &cross, open, &ignored) - in->cost;
		in->io = in->io && dataLast(in, &cross);
	}
	switch (in->kind) {
	case K_JMP:
	case K_JSR:
		in->len = 3;
		break;
	case K_RTS:
		in->len = 1;
		break;
	case K_STEP_JUMP:
		in->len = in->opcode == 0x6C || in->opcode == 0x7C ? 3 : 1;
		break;
	}
	// Where the data may be outside the RAM
	uint32_t top = jit->io.ramTop;
	switch (in->mode) {
	case M_ABS:
		if (in->var) {
			in->mayIo = in->kind != K_JMP && in->kind != K_JSR;
		} else if (in->kind != K_JMP && in->kind != K_JSR && in->operand >= top) {
			in->mayIo = true;
			if (!in->io) {
				in->kind = K_STEP;
			}
		}
		break;
	case M_ABX:
	case M_ABY:
		if (in->var) {
			in->mayIo = true;
		} else if (in->operand >= top && !in->io) {
			in->kind = K_STEP;
		} else if (in->operand + 0xFFu >= top) {
			in->mayIo = true;
		}
		break;
	case M_IZX:
	case M_IZY:
	case M_IZP:
		in->mayIo = true;
		break;
	}
	if (in->kind == K_STEP || in->kind == K_STEP_JUMP) {
		in->mode = M_IMP;
		in->mayIo = in->io = false;
		in->var = false;
	}
}

// Whether compiled code depends on the instruction's byte at offset (the interpreter reads its
// operands, and so does compiled code that reads them as it runs)
static bool fixedByte(const struct Inst* in, int offset) {
	return !offset || (in->kind != K_STEP && in->kind != K_STEP_JUMP && !in->var);
}

// --- Blocks

static void markCode(struct Jit* jit, const struct Block* block) {
	for (uint32_t a = block->pc; a < block->end; a++) {
		uint32_t at = a - block->pc;
		if (!(block->loose[at >> 3] >> (at & 7) & 1)) {
			jit->codeMap[a] = 1;
		}
	}
}

static void unlinkOut(struct Block* block) {
	for (int i = 0; i < block->linkCount; i++) {
		struct Link* link = &block->links[i];
		struct Block* to = link->to;
		if (!to) {
			continue;
		}
		for (struct Link** at = &to->incoming; *at; at = &(*at)->nextIn) {
			if (*at == link) {
				*at = link->nextIn;
				break;
			}
		}
		link->to = NULL;
	}
}

static void freeBlock(struct Block* block) {
	free(block->links);
	free(block);
}

// Takes a block out of use. Its code stays where it is until the code memory is emptied, as it may
// be running.
static void removeBlock(struct Jit* jit, struct Block* block) {
	block->valid = false;
	jit->lookup[block->pc] = jit->missRoutine;
	for (struct Link* link = block->incoming; link; link = link->nextIn) {
		backendPatch(link->site, link->stub);
		link->to = NULL;
	}
	block->incoming = NULL;
	unlinkOut(block);
	for (struct Block** at = &jit->pages[block->pc >> 8]; *at; at = &(*at)->nextInPage) {
		if (*at == block) {
			*at = block->nextInPage;
			break;
		}
	}
	block->nextInPage = jit->dead;
	jit->dead = block;
	jit->invalidations++;
}

// Throws away the blocks compiled from any of [start, end); returns whether one was block.
static bool invalidate(struct Jit* jit, uint32_t start, uint32_t end, const struct Block* block) {
	bool hit = false;
	uint32_t from = start, to = end;
	int first = (int) (start >> 8) - 1;
	int last = (int) ((end - 1) >> 8);
	for (int page = first < 0 ? 0 : first; page <= last && page < 256; page++) {
		struct Block* b = jit->pages[page];
		while (b) {
			struct Block* next = b->nextInPage;
			if (b->pc < end && b->end > start) {
				hit |= b == block;
				from = b->pc < from ? b->pc : from;
				to = b->end > to ? b->end : to;
				removeBlock(jit, b);
			}
			b = next;
		}
	}
	memset(jit->codeMap + from, 0, to - from);
	first = (int) (from >> 8) - 1;
	last = (int) ((to - 1) >> 8);
	for (int page = first < 0 ? 0 : first; page <= last && page < 256; page++) {
		for (struct Block* b = jit->pages[page]; b; b = b->nextInPage) {
			markCode(jit, b);
		}
	}
	return hit;
}

static void freeAll(struct Jit* jit) {
	for (int page = 0; page < 256; page++) {
		struct Block* b = jit->pages[page];
		while (b) {
			struct Block* next = b->nextInPage;
			freeBlock(b);
			b = next;
		}
		jit->pages[page] = NULL;
	}
	while (jit->dead) {
		struct Block* next = jit->dead->nextInPage;
		freeBlock(jit->dead);
		jit->dead = next;
	}
}

void jitFlush(struct Jit* jit) {
	freeAll(jit);
	for (int i = 0; i < 0x10000; i++) {
		jit->lookup[i] = jit->missRoutine;
	}
	memset(jit->codeMap, 0, 0x10000);
	jit->codeNext = jit->codeStart;
	jit->flushes++;
}

void jitMemory(struct Jit* jit, uint32_t ramTop, int saving) {
	if (jit->io.ramTop != ramTop || jit->io.saving != saving) {
		jit->io.ramTop = ramTop;
		jit->io.saving = saving;
		jitFlush(jit);
		// Compiled code running was made for the old ones: it stops at the end of the instruction
		jit->leave = 1;
	}
}

// Compiled code running stops at the end of the instruction, as what it was compiled from may have
// changed.
void jitWritten(struct Jit* jit, uint32_t address, uint32_t size) {
	uint32_t end = address + size > 0x10000 ? 0x10000 : address + size;
	for (uint32_t a = address; a < end; a++) {
		if (jit->codeMap[a]) {
			if (size == 1 && jit->smc[a] < 255) {
				jit->smc[a]++;
			}
			invalidate(jit, a, end, NULL);
			jit->leave = 1;
			return;
		}
	}
}

const uint8_t* jitCodeMap(const struct Jit* jit) {
	return jit->codeMap;
}

static struct Block* compile(struct Jit* jit, uint16_t pc) {
	struct Inst insts[MAX_BLOCK_INSTS];
	int count = 0;
	uint32_t at = pc;
	bool open = false;
	while (count < MAX_BLOCK_INSTS && at < jit->io.ramTop) {
		struct Inst* in = &insts[count];
		decode(jit, (uint16_t) at, open, in);
		if (at + in->len > jit->io.ramTop) {
			break;
		}
		count++;
		at += in->len;
		open = in->openOut;
		if (jitEndsBlock(in)) {
			break;
		}
	}
	if (!count) {
		return NULL;
	}
	struct Block* block = calloc(1, sizeof(*block));
	// Each branch, the end, and a jump to somewhere known can be linked
	block->links = calloc((size_t) count + 1, sizeof(*block->links));
	if (!block || !block->links) {
		free(block);
		return NULL;
	}
	block->pc = pc;
	block->end = at;
	for (int i = 0; i < count; i++) {
		for (int k = 1; k < insts[i].len; k++) {
			if (!fixedByte(&insts[i], k)) {
				uint32_t off = insts[i].pc + k - pc;
				block->loose[off >> 3] |= (uint8_t) (1 << (off & 7));
			}
		}
	}
	for (int attempt = 0; attempt < 2; attempt++) {
		if (jit->codeEnd - jit->codeNext < BLOCK_ROOM) {
			jitFlush(jit);
		}
		block->linkCount = 0;
		if (backendCompile(jit, block, insts, count)) {
			break;
		}
		if (attempt) {
			freeBlock(block);
			return NULL;
		}
		jitFlush(jit);
	}
	block->valid = true;
	block->nextInPage = jit->pages[pc >> 8];
	jit->pages[pc >> 8] = block;
	jit->lookup[pc] = block->entry;
	markCode(jit, block);
	jit->compiles++;
	return block;
}

static struct Block* blockAt(struct Jit* jit, uint16_t pc) {
	if (jit->lookup[pc] == jit->missRoutine) {
		return NULL;
	}
	for (struct Block* b = jit->pages[pc >> 8]; b; b = b->nextInPage) {
		if (b->pc == pc) {
			return b;
		}
	}
	return NULL;
}

// The compiled code for pc. Coming back into the middle of a block (from an interrupt), the
// interpreter runs on for a while rather than a block compiled from every place that happens.
static void* entryFor(struct Jit* jit, uint32_t pc, bool mid) {
	if (pc >= jit->io.ramTop) {
		return NULL;
	}
	void* entry = jit->lookup[pc];
	if (entry != jit->missRoutine) {
		jit->midSteps = 0;
		return entry;
	}
	if (mid && jit->codeMap[pc] && ++jit->midSteps <= MID_STEPS) {
		return NULL;
	}
	jit->midSteps = 0;
	struct Block* block = compile(jit, (uint16_t) pc);
	return block ? block->entry : NULL;
}

// The console's fetch saving as compiled code counts it: open (or not) before the instruction at pc
static void settle(struct Jit* jit, uint16_t pc, bool open) {
	bool now = *jit->io.open;
	if (now != open && jit->io.saving && (pc & jit->io.mask)) {
		*jit->io.ticks += now ? -(int64_t) jit->io.saving : jit->io.saving;
	}
	*jit->io.open = open;
}

bool jitRun(struct Jit* jit) {
	struct M6502* c = jit->cpu;
	if (busy(c)) {
		return false;
	}
	void* entry = entryFor(jit, c->pc, true);
	if (!entry) {
		return false;
	}
	bool leave = false;
	jit->deadline = jit->io.due(jit->io.console, &leave);
	if (leave || busy(c)) {
		return true;
	}
	jit->leave = 0;
	settle(jit, c->pc, false);
	for (;;) {
		jit->enters++;
		int reason = backendEnter(jit, entry);
		if (reason == EXIT_LEAVE) {
			return true;
		}
		if (reason == EXIT_LOOKUP) {
			entry = entryFor(jit, jit->exitPc, true);
			if (!entry) {
				return true;
			}
			continue;
		}
		struct Link* link = jit->exitLink;
		uint64_t flushes = jit->flushes;
		struct Block* target = blockAt(jit, link->target);
		if (!target) {
			target = link->target < jit->io.ramTop ? compile(jit, link->target) : NULL;
		}
		if (!target) {
			return true;
		}
		if (flushes == jit->flushes && link->from->valid) {
			backendPatch(link->site, target->entry);
			link->to = target;
			link->nextIn = target->incoming;
			target->incoming = link;
		}
		entry = target->entry;
	}
}

// --- Helpers for the shared routines

bool jitHelperDue(struct Jit* jit) {
	bool written = jit->leave, leave = false;
	jit->leave = 0;
	jit->deadline = jit->io.due(jit->io.console, &leave);
	leave |= written;
	return leave || busy(jit->cpu);
}

// packed: the instruction's address, and bits 16 and 17 whether the fetch saving applies before it
// and is counted on after it
bool jitHelperStep(struct Jit* jit, uint32_t packed) {
	struct M6502* c = jit->cpu;
	c->pc = (uint16_t) packed;
	*jit->io.open = packed >> 16 & 1;
	jit->steps++;
	jit->leave = 0;
	jit->io.step(jit->io.console);
	bool written = jit->leave, leave = false;
	jit->leave = 0;
	jit->deadline = jit->io.due(jit->io.console, &leave);
	leave |= written;
	if (leave || busy(c)) {
		return true;
	}
	settle(jit, c->pc, packed >> 17 & 1);
	return false;
}

// A write to RAM compiled code came from; packed has the address and, in bits 16-23, the byte.
bool jitHelperWrite(struct Jit* jit, uint32_t packed, struct Block* block) {
	uint16_t address = (uint16_t) packed;
	jit->io.ram[address] = (uint8_t) (packed >> 16);
	if (jit->smc[address] < 255) {
		jit->smc[address]++;
	}
	if (!invalidate(jit, address, address + 1u, block)) {
		return false;
	}
	jit->leave = 1;
	return true;
}

uint32_t jitHelperIoRead(struct Jit* jit, uint32_t address, uint32_t before, int64_t t) {
	uint64_t* ticks = jit->io.ticks;
	*ticks = jit->deadline + (uint64_t) t + before;
	uint8_t value = jit->io.read(jit->io.console, (uint16_t) address);
	jit->deadline = *ticks - before - (uint32_t) jit->io.accessTicks;
	return value;
}

void jitHelperIoWrite(struct Jit* jit, uint32_t packed, uint32_t before, int64_t t) {
	uint64_t* ticks = jit->io.ticks;
	*ticks = jit->deadline + (uint64_t) t + before;
	jit->io.write(jit->io.console, (uint16_t) packed, (uint8_t) (packed >> 16));
	jit->deadline = *ticks - before - (uint32_t) jit->io.accessTicks;
}

// --- Setting up

struct Jit* jitCreate(const struct JitConsole* console) {
	struct Jit* jit = calloc(1, sizeof(*jit));
	if (!jit) {
		return NULL;
	}
	jit->io = *console;
	jit->cpu = console->cpu;
	jit->ticks = console->ticks;
	jit->ram = console->ram;
	jit->open = console->open;
	jit->codeMap = calloc(1, 0x10000);
	jit->smc = calloc(1, 0x10000);
	jit->lookup = calloc(0x10000, sizeof(void*));
	jit->code = mmap(NULL, CODE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (!jit->codeMap || !jit->smc || !jit->lookup || jit->code == MAP_FAILED) {
		if (jit->code == MAP_FAILED) {
			jit->code = NULL;
		}
		jitDestroy(jit);
		return NULL;
	}
	for (int p = 0; p < 256; p++) {
		bool n = p & FLAG_N, z = p & FLAG_Z;
		jit->nzOfP[p] = n && z ? 0x100 : n ? 0x80 : z ? 0 : 1;
	}
	for (int e = 0; e < 512; e++) {
		jit->pOfNz[e] = (e & 0x180 ? FLAG_N : 0) | (e & 0xFF ? 0 : FLAG_Z);
	}
	jit->codeEnd = jit->code + CODE_SIZE;
	jit->codeNext = jit->code;
	if (!backendInit(jit)) {
		jitDestroy(jit);
		return NULL;
	}
	jit->codeStart = jit->codeNext;
	jitFlush(jit);
	jit->flushes = 0;
	return jit;
}

void jitDestroy(struct Jit* jit) {
	if (!jit) {
		return;
	}
	if (getenv("ATR_DEBUG")) {
		fprintf(stderr, "jit: %llu compiles, %llu flushes, %llu invalidations, %llu steps, %llu enters, %zu KiB code\n",
			(unsigned long long) jit->compiles, (unsigned long long) jit->flushes,
			(unsigned long long) jit->invalidations, (unsigned long long) jit->steps,
			(unsigned long long) jit->enters, jit->code ? (size_t) (jit->codeNext - jit->codeStart) >> 10 : 0);
	}
	freeAll(jit);
	if (jit->code) {
		munmap(jit->code, CODE_SIZE);
	}
	free(jit->codeMap);
	free(jit->smc);
	free(jit->lookup);
	free(jit);
}
