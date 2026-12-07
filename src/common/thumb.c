/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "thumb.h"

#include <string.h>

// The Thumb instruction set of ARMv4T, from the ARM7TDMI data sheet's instruction formats 1-19.
// r[15] holds the address of the next instruction; an instruction that reads the PC sees its own
// address plus 4, as the pipeline shows it.

enum { RAM_BASE = 0x40000000 };

static bool fault(struct Thumb* t, const char* why, uint32_t address) {
	if (!t->fault) {
		t->fault = why;
		t->faultAddress = address;
	}
	return false;
}

static const uint8_t* where(struct Thumb* t, uint32_t address, unsigned size, bool write) {
	if (address < t->romSize && address + size <= t->romSize) {
		if (write) {
			// Flash can't be written this way; the Harmony ignores it
			return NULL;
		}
		return t->rom + address;
	}
	if (address >= RAM_BASE && address - RAM_BASE + size <= t->ramSize) {
		if (write && t->guarded && t->guarded(t, address - RAM_BASE)) {
			return NULL;
		}
		return t->ram + (address - RAM_BASE);
	}
	// The LPC2103's peripherals (timers, the memory accelerator) read as zero here
	if (address < RAM_BASE || address >= RAM_BASE + 0x01000000) {
		return NULL;
	}
	fault(t, "access outside RAM", address);
	return NULL;
}

static uint32_t read(struct Thumb* t, uint32_t address, unsigned size) {
	address &= ~(size - 1);
	const uint8_t* p = where(t, address, size, false);
	if (!p) {
		return 0;
	}
	uint32_t v = 0;
	for (unsigned i = 0; i < size; i++) {
		v |= (uint32_t) p[i] << (i * 8);
	}
	return v;
}

static void write(struct Thumb* t, uint32_t address, unsigned size, uint32_t value) {
	address &= ~(size - 1);
	uint8_t* p = (uint8_t*) where(t, address, size, true);
	if (!p) {
		return;
	}
	for (unsigned i = 0; i < size; i++) {
		p[i] = (uint8_t) (value >> (i * 8));
	}
}

static void nz(struct Thumb* t, uint32_t v) {
	t->n = v >> 31;
	t->z = !v;
}

static uint32_t add(struct Thumb* t, uint32_t a, uint32_t b, bool carry) {
	uint64_t wide = (uint64_t) a + b + carry;
	uint32_t r = (uint32_t) wide;
	nz(t, r);
	t->c = wide >> 32;
	t->v = ((a ^ r) & (b ^ r)) >> 31;
	return r;
}

static uint32_t sub(struct Thumb* t, uint32_t a, uint32_t b, bool carry) {
	return add(t, a, ~b, carry);
}

// A shift by a register's amount (the ALU forms) or an immediate one (amount 32 for LSR/ASR #0)
static uint32_t shift(struct Thumb* t, int kind, uint32_t v, uint32_t amount) {
	if (!amount) {
		return v;
	}
	switch (kind) {
	case 0: // LSL
		t->c = amount <= 32 ? (amount == 32 ? v & 1 : v >> (32 - amount) & 1) : 0;
		return amount < 32 ? v << amount : 0;
	case 1: // LSR
		t->c = amount <= 32 ? v >> (amount - 1) & 1 : 0;
		return amount < 32 ? v >> amount : 0;
	case 2: // ASR
		if (amount >= 32) {
			t->c = v >> 31;
			return v >> 31 ? 0xFFFFFFFF : 0;
		}
		t->c = v >> (amount - 1) & 1;
		return (uint32_t) ((int32_t) v >> amount);
	default: { // ROR
		amount &= 31;
		uint32_t r = amount ? v >> amount | v << (32 - amount) : v;
		t->c = r >> 31;
		return r;
	}
	}
}

static bool condition(const struct Thumb* t, int cond) {
	switch (cond) {
	case 0: return t->z;
	case 1: return !t->z;
	case 2: return t->c;
	case 3: return !t->c;
	case 4: return t->n;
	case 5: return !t->n;
	case 6: return t->v;
	case 7: return !t->v;
	case 8: return t->c && !t->z;
	case 9: return !t->c || t->z;
	case 10: return t->n == t->v;
	case 11: return t->n != t->v;
	case 12: return !t->z && t->n == t->v;
	case 13: return t->z || t->n != t->v;
	default: return true;
	}
}

static int32_t signExtend(uint32_t v, int bits) {
	return (int32_t) (v << (32 - bits)) >> (32 - bits);
}

// One instruction at r[15]; false when it faulted
static bool step(struct Thumb* t) {
	uint32_t at = t->r[15];
	if (at & 1) {
		return fault(t, "odd PC", at);
	}
	uint32_t op = read(t, at, 2);
	uint32_t pc = at + 4;
	uint32_t* r = t->r;
	r[15] = at + 2;
	int rd = op & 7, rs = op >> 3 & 7;
	switch (op >> 13) {
	case 0:
		if ((op >> 11 & 3) != 3) {
			// LSL, LSR, ASR by an immediate
			int kind = op >> 11 & 3;
			uint32_t amount = op >> 6 & 31;
			if (!amount && kind) {
				amount = 32;
			}
			r[rd] = shift(t, kind, r[rs], amount);
			nz(t, r[rd]);
		} else {
			// ADD, SUB with a register or a 3-bit immediate
			uint32_t b = op & 0x400 ? op >> 6 & 7 : r[op >> 6 & 7];
			r[rd] = op & 0x200 ? sub(t, r[rs], b, true) : add(t, r[rs], b, false);
		}
		return true;
	case 1: {
		// MOV, CMP, ADD, SUB with an 8-bit immediate
		int d = op >> 8 & 7;
		uint32_t imm = op & 0xFF;
		switch (op >> 11 & 3) {
		case 0: r[d] = imm; nz(t, imm); break;
		case 1: sub(t, r[d], imm, true); break;
		case 2: r[d] = add(t, r[d], imm, false); break;
		default: r[d] = sub(t, r[d], imm, true); break;
		}
		return true;
	}
	case 2:
		if ((op >> 10) == 0x10) {
			// The ALU operations
			uint32_t a = r[rd], b = r[rs];
			switch (op >> 6 & 15) {
			case 0: r[rd] = a & b; nz(t, r[rd]); break;
			case 1: r[rd] = a ^ b; nz(t, r[rd]); break;
			case 2: r[rd] = shift(t, 0, a, b & 0xFF); nz(t, r[rd]); break;
			case 3: r[rd] = shift(t, 1, a, b & 0xFF); nz(t, r[rd]); break;
			case 4: r[rd] = shift(t, 2, a, b & 0xFF); nz(t, r[rd]); break;
			case 5: r[rd] = add(t, a, b, t->c); break;
			case 6: r[rd] = sub(t, a, b, t->c); break;
			case 7: r[rd] = shift(t, 3, a, b & 0xFF); nz(t, r[rd]); break;
			case 8: nz(t, a & b); break;
			case 9: r[rd] = sub(t, 0, b, true); break;
			case 10: sub(t, a, b, true); break;
			case 11: add(t, a, b, false); break;
			case 12: r[rd] = a | b; nz(t, r[rd]); break;
			case 13: r[rd] = a * b; nz(t, r[rd]); break;
			case 14: r[rd] = a & ~b; nz(t, r[rd]); break;
			default: r[rd] = ~b; nz(t, r[rd]); break;
			}
			return true;
		}
		if ((op >> 10) == 0x11) {
			// ADD, CMP, MOV with the high registers, and BX
			int d = (op & 7) | (op >> 4 & 8), m = op >> 3 & 15;
			uint32_t b = m == 15 ? pc : r[m];
			uint32_t a = d == 15 ? pc : r[d];
			switch (op >> 8 & 3) {
			case 0:
				r[d] = a + b;
				break;
			case 1:
				sub(t, a, b, true);
				return true;
			case 2:
				r[d] = b;
				break;
			default:
				if (!(b & 1)) {
					// To ARM code: the end of the call if it is the way back
					if (b != t->exit && t->armRoutine && t->armRoutine(t, at)) {
						r[15] = r[14] & ~1u;
						return true;
					}
					r[15] = b;
					return b == t->exit ? true : fault(t, "BX to ARM code", b);
				}
				r[15] = b & ~1u;
				return true;
			}
			if (d == 15) {
				r[15] &= ~1u;
			}
			return true;
		}
		if ((op >> 11) == 9) {
			// LDR from the literal pool
			r[op >> 8 & 7] = read(t, (pc & ~3u) + (op & 0xFF) * 4, 4);
			return true;
		}
		{
			// Loads and stores with a register offset
			uint32_t address = r[rs] + r[op >> 6 & 7];
			switch (op >> 9 & 7) {
			case 0: write(t, address, 4, r[rd]); break;
			case 1: write(t, address, 2, r[rd]); break;
			case 2: write(t, address, 1, r[rd]); break;
			case 3: r[rd] = (uint32_t) (int8_t) read(t, address, 1); break;
			case 4: r[rd] = read(t, address, 4); break;
			case 5: r[rd] = read(t, address, 2); break;
			case 6: r[rd] = read(t, address, 1); break;
			default: r[rd] = (uint32_t) (int16_t) read(t, address, 2); break;
			}
			return true;
		}
	case 3: {
		// LDR, STR, LDRB, STRB with a 5-bit immediate offset
		bool byte = op & 0x1000, load = op & 0x800;
		uint32_t address = r[rs] + (op >> 6 & 31) * (byte ? 1 : 4);
		if (load) {
			r[rd] = read(t, address, byte ? 1 : 4);
		} else {
			write(t, address, byte ? 1 : 4, r[rd]);
		}
		return true;
	}
	case 4:
		if (!(op & 0x1000)) {
			// LDRH, STRH with an immediate offset
			uint32_t address = r[rs] + (op >> 6 & 31) * 2;
			if (op & 0x800) {
				r[rd] = read(t, address, 2);
			} else {
				write(t, address, 2, r[rd]);
			}
		} else {
			// LDR, STR relative to SP
			int d = op >> 8 & 7;
			uint32_t address = r[13] + (op & 0xFF) * 4;
			if (op & 0x800) {
				r[d] = read(t, address, 4);
			} else {
				write(t, address, 4, r[d]);
			}
		}
		return true;
	case 5:
		if (!(op & 0x1000)) {
			// ADD rd, PC or SP, #imm
			r[op >> 8 & 7] = (op & 0x800 ? r[13] : pc & ~3u) + (op & 0xFF) * 4;
			return true;
		}
		if ((op & 0xFF00) == 0xB000) {
			// ADD SP, #+-imm
			uint32_t imm = (op & 0x7F) * 4;
			r[13] = op & 0x80 ? r[13] - imm : r[13] + imm;
			return true;
		}
		if ((op & 0x0600) == 0x0400) {
			// PUSH and POP
			bool pop = op & 0x800, extra = op & 0x100;
			if (pop) {
				uint32_t sp = r[13];
				for (int i = 0; i < 8; i++) {
					if (op >> i & 1) {
						r[i] = read(t, sp, 4);
						sp += 4;
					}
				}
				if (extra) {
					r[15] = read(t, sp, 4) & ~1u;
					sp += 4;
				}
				r[13] = sp;
			} else {
				int count = __builtin_popcount(op & 0xFF) + extra;
				uint32_t sp = r[13] - count * 4;
				r[13] = sp;
				for (int i = 0; i < 8; i++) {
					if (op >> i & 1) {
						write(t, sp, 4, r[i]);
						sp += 4;
					}
				}
				if (extra) {
					write(t, sp, 4, r[14]);
				}
			}
			return true;
		}
		return fault(t, "undefined instruction", at);
	case 6:
		if (!(op & 0x1000)) {
			// LDMIA, STMIA
			int b = op >> 8 & 7;
			uint32_t address = r[b];
			for (int i = 0; i < 8; i++) {
				if (op >> i & 1) {
					if (op & 0x800) {
						r[i] = read(t, address, 4);
					} else {
						write(t, address, 4, r[i]);
					}
					address += 4;
				}
			}
			// A load into the base register keeps what was loaded
			if (!(op & 0x800) || !(op >> b & 1)) {
				r[b] = address;
			}
			return true;
		}
		if ((op >> 8 & 15) == 15) {
			return fault(t, "SWI", at);
		}
		if ((op >> 8 & 15) == 14) {
			return fault(t, "undefined instruction", at);
		}
		if (condition(t, op >> 8 & 15)) {
			r[15] = pc + signExtend(op & 0xFF, 8) * 2;
		}
		return true;
	default:
		switch (op >> 11 & 3) {
		case 0:
			r[15] = pc + signExtend(op & 0x7FF, 11) * 2;
			return true;
		case 2:
			// BL's first half: the high part of the offset
			r[14] = pc + (uint32_t) (signExtend(op & 0x7FF, 11) << 12);
			return true;
		case 3: {
			uint32_t target = r[14] + (op & 0x7FF) * 2;
			r[14] = (at + 2) | 1;
			r[15] = target;
			return true;
		}
		default:
			return fault(t, "BLX (ARMv5)", at);
		}
	}
}

bool thumbCall(struct Thumb* t, uint32_t start, uint32_t lr, uint32_t sp, uint64_t limit) {
	memset(t->r, 0, sizeof(t->r));
	t->n = t->z = t->c = t->v = false;
	t->fault = NULL;
	t->r[13] = sp;
	t->r[14] = lr;
	t->r[15] = start & ~1u;
	lr &= ~1u;
	t->exit = lr;
	for (uint64_t i = 0; i < limit; i++) {
		if (!step(t)) {
			t->instructions += i;
			return false;
		}
		if (t->r[15] == lr) {
			t->instructions += i + 1;
			return true;
		}
	}
	return fault(t, "ran too long", t->r[15]);
}
