/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The 6502, one bus access per cycle. Included by each console after it defines:
//   M6502_NAME(x)       a prefix for the functions made here (e.g. a26Cpu##x)
//   M6502_BUS           the type passed through to the bus (the console)
//   M6502_RD(m, a)      a read cycle at a, giving the byte
//   M6502_RD_DATA(m, a) optionally, a read of an instruction's data (M6502_RD if not defined)
//   M6502_WR(m, a, v)   a write cycle
//   M6502_CMOS          0 for the NMOS chip with its undocumented opcodes; 1 for a 65C02 without
//                       the bit instructions (the 65SC02, Synertek's); 2 with them (Rockwell's);
//                       3 with WAI and STP too (WDC's)
// and gets M6502_NAME(Step), which runs one instruction or interrupt, and M6502_NAME(Reset).
//
// Checked cycle by cycle against Tom Harte's SingleStepTests (tests/sst.c).

#ifndef M6502_CMOS
#define M6502_CMOS 0
#endif

#ifndef M6502_RD_DATA
#define M6502_RD_DATA(m, a) M6502_RD(m, a)
#endif

#define RD(a) M6502_NAME(Read)(m, c, (uint16_t) (a))
// An immediate operand is an instruction byte
#define RDD(a) (imm ? RD(a) : M6502_NAME(ReadData)(m, c, (uint16_t) (a)))
#define WR(a, v) M6502_NAME(Write)(m, c, (uint16_t) (a), (uint8_t) (v))

// Interrupts are sampled at the end of every cycle; I's value then is what counts.
static inline void M6502_NAME(Sample)(struct M6502* c) {
	c->intPrev = c->intNow;
	c->intNow = c->nmi || (c->irq && !(c->p & FLAG_I));
}

static inline uint8_t M6502_NAME(Read)(M6502_BUS* m, struct M6502* c, uint16_t a) {
	uint8_t v = M6502_RD(m, a);
	M6502_NAME(Sample)(c);
	return v;
}

static inline uint8_t M6502_NAME(ReadData)(M6502_BUS* m, struct M6502* c, uint16_t a) {
	uint8_t v = M6502_RD_DATA(m, a);
	M6502_NAME(Sample)(c);
	return v;
}

static inline void M6502_NAME(Write)(M6502_BUS* m, struct M6502* c, uint16_t a, uint8_t v) {
	M6502_WR(m, a, v);
	M6502_NAME(Sample)(c);
}

#define SETNZ(v) (c->p = (c->p & ~(FLAG_N | FLAG_Z)) | ((v) & 0x80) | ((uint8_t) (v) ? 0 : FLAG_Z))
#define SETC(cond) (c->p = (c->p & ~FLAG_C) | ((cond) ? FLAG_C : 0))
#define SETV(cond) (c->p = (c->p & ~FLAG_V) | ((cond) ? FLAG_V : 0))
#define PUSH(v) (WR(0x100 | c->s, v), c->s--)
#define PULL() (c->s++, RD(0x100 | c->s))

// IRQ, NMI and BRK share one sequence. An NMI that arrives before the vector is read takes it
// over, even from a BRK (whose B flag is still pushed).
static void M6502_NAME(Interrupt)(M6502_BUS* m, struct M6502* c, bool brk) {
	if (brk) {
		RD(c->pc++);
	} else {
		RD(c->pc);
		RD(c->pc);
	}
	PUSH(c->pc >> 8);
	PUSH(c->pc);
	uint16_t vector = 0xFFFE;
	if (c->nmi) {
		c->nmi = false;
		vector = 0xFFFA;
	}
	PUSH((c->p & ~FLAG_B) | FLAG_U | (brk ? FLAG_B : 0));
#if !M6502_CMOS
	if (c->nmi && vector == 0xFFFE) {
		// An NMI that comes on the cycle P is pushed is too late to take the vector over and is
		// lost (Altirra's "blocked NMI", which Acid800 checks)
		c->nmi = false;
	}
#endif
	c->p |= FLAG_I;
#if M6502_CMOS
	c->p &= ~FLAG_D;
#endif
	uint16_t lo = RD(vector);
	c->pc = lo | RD(vector + 1) << 8;
	// The handler's first instruction always runs
	c->intPrev = false;
}

// Reset: the interrupt sequence with the three pushes turned into reads.
static inline void M6502_NAME(Reset)(M6502_BUS* m, struct M6502* c) {
	c->jammed = c->waiting = c->nmi = false;
	RD(c->pc);
	RD(c->pc);
	RD(0x100 | c->s--);
	RD(0x100 | c->s--);
	RD(0x100 | c->s--);
	c->p |= FLAG_I | FLAG_U;
#if M6502_CMOS
	c->p &= ~FLAG_D;
#endif
	uint16_t lo = RD(0xFFFC);
	c->pc = lo | RD(0xFFFD) << 8;
	c->intPrev = c->intNow = false;
}

// The address of abs,X and abs,Y. The chip adds the index to the low byte first and reads from
// there, a page short, when the sum carried or when the instruction will write.
static inline uint16_t M6502_NAME(Indexed)(M6502_BUS* m, struct M6502* c, uint8_t index, bool always) {
	uint16_t base = RD(c->pc++);
	base |= RD(c->pc++) << 8;
	uint16_t ea = base + index;
	if (always || (ea ^ base) & 0xFF00) {
#if M6502_CMOS
		// The 65C02 reads the instruction's last byte again instead
		RD(c->pc - 1);
#else
		RD((base & 0xFF00) | (ea & 0xFF));
#endif
	}
	return ea;
}

static inline uint16_t M6502_NAME(IndirectY)(M6502_BUS* m, struct M6502* c, bool always) {
	uint8_t zp = RD(c->pc++);
	uint16_t base = RD(zp);
	base |= RD((uint8_t) (zp + 1)) << 8;
	uint16_t ea = base + c->y;
	if (always || (ea ^ base) & 0xFF00) {
#if M6502_CMOS
		RD(c->pc - 1);
#else
		RD((base & 0xFF00) | (ea & 0xFF));
#endif
	}
	return ea;
}

static inline uint16_t M6502_NAME(IndirectX)(M6502_BUS* m, struct M6502* c) {
	uint8_t zp = RD(c->pc++);
	RD(zp);
	zp += c->x;
	uint16_t ea = RD(zp);
	return ea | RD((uint8_t) (zp + 1)) << 8;
}

static inline void M6502_NAME(Adc)(M6502_BUS* m, struct M6502* c, uint16_t ea, uint8_t v) {
	unsigned carry = c->p & FLAG_C;
	if (!(c->p & FLAG_D)) {
		unsigned sum = c->a + v + carry;
		SETV(~(c->a ^ v) & (c->a ^ sum) & 0x80);
		SETC(sum > 0xFF);
		c->a = sum;
		SETNZ(c->a);
		return;
	}
#if M6502_CMOS
	// A cycle longer than binary, with N and Z from the decimal result
	unsigned lo = (c->a & 15) + (v & 15) + carry;
	unsigned hi = (c->a >> 4) + (v >> 4);
	if (lo > 9) {
		lo += 6;
		hi++;
	}
	SETV(~(c->a ^ v) & (c->a ^ (hi << 4)) & 0x80);
	if (hi > 9) {
		hi += 6;
	}
	SETC(hi > 15);
	c->a = hi << 4 | (lo & 15);
	// The extra cycle reads the operand again (with an immediate one, the address is whatever
	// the chip's address latch was left with)
	RD(ea);
	SETNZ(c->a);
#else
	// Z is the binary sum's; N and V are from before the high digit is corrected
	unsigned lo = (c->a & 15) + (v & 15) + carry;
	unsigned hi = (c->a >> 4) + (v >> 4);
	c->p = (c->p & ~FLAG_Z) | ((uint8_t) (c->a + v + carry) ? 0 : FLAG_Z);
	if (lo > 9) {
		lo += 6;
		hi++;
	}
	c->p = (c->p & ~FLAG_N) | ((hi << 4) & 0x80);
	SETV(~(c->a ^ v) & (c->a ^ (hi << 4)) & 0x80);
	if (hi > 9) {
		hi += 6;
	}
	SETC(hi > 15);
	c->a = hi << 4 | (lo & 15);
	(void) m;
	(void) ea;
#endif
}

static inline void M6502_NAME(Sbc)(M6502_BUS* m, struct M6502* c, uint16_t ea, uint8_t v) {
	unsigned borrow = !(c->p & FLAG_C);
	unsigned diff = c->a - v - borrow;
	bool decimal = c->p & FLAG_D;
	uint8_t a = c->a;
	SETV((a ^ v) & (a ^ diff) & 0x80);
	SETC(diff < 0x100);
	c->a = diff;
	SETNZ(c->a);
	if (!decimal) {
		return;
	}
#if M6502_CMOS
	int lo = (a & 15) - (v & 15) - (int) borrow;
	int result = (int) diff & 0xFF;
	if (diff > 0xFF) {
		result -= 0x60;
	}
	if (lo < 0) {
		result -= 6;
	}
	c->a = result;
	RD(ea);
	SETNZ(c->a);
#else
	// The flags are the binary subtraction's
	int lo = (a & 15) - (v & 15) - (int) borrow;
	int hi = (a >> 4) - (v >> 4);
	if (lo & 16) {
		lo -= 6;
		hi--;
	}
	if (hi & 16) {
		hi -= 6;
	}
	c->a = (uint8_t) ((unsigned) hi << 4 | (lo & 15));
	(void) m;
	(void) ea;
#endif
}

static inline void M6502_NAME(Cmp)(struct M6502* c, uint8_t r, uint8_t v) {
	SETC(r >= v);
	SETNZ((uint8_t) (r - v));
}

static inline uint8_t M6502_NAME(Asl)(struct M6502* c, uint8_t v) {
	SETC(v & 0x80);
	v <<= 1;
	SETNZ(v);
	return v;
}

static inline uint8_t M6502_NAME(Lsr)(struct M6502* c, uint8_t v) {
	SETC(v & 1);
	v >>= 1;
	SETNZ(v);
	return v;
}

static inline uint8_t M6502_NAME(Rol)(struct M6502* c, uint8_t v) {
	uint8_t in = c->p & FLAG_C;
	SETC(v & 0x80);
	v = v << 1 | in;
	SETNZ(v);
	return v;
}

static inline uint8_t M6502_NAME(Ror)(struct M6502* c, uint8_t v) {
	uint8_t in = (c->p & FLAG_C) << 7;
	SETC(v & 1);
	v = v >> 1 | in;
	SETNZ(v);
	return v;
}

static inline uint8_t M6502_NAME(Inc)(struct M6502* c, uint8_t v) {
	v++;
	SETNZ(v);
	return v;
}

static inline uint8_t M6502_NAME(Dec)(struct M6502* c, uint8_t v) {
	v--;
	SETNZ(v);
	return v;
}

static inline void M6502_NAME(Bit)(struct M6502* c, uint8_t v) {
	c->p = (c->p & ~(FLAG_N | FLAG_V | FLAG_Z)) | (v & 0xC0) | (c->a & v ? 0 : FLAG_Z);
}

// A branch polls for interrupts during its operand fetch and, when it crosses a page, again in
// the cycle before last; a taken branch within the page is not interrupted until the instruction
// after it.
static inline void M6502_NAME(Branch)(M6502_BUS* m, struct M6502* c, bool taken) {
	int8_t offset = (int8_t) RD(c->pc++);
	if (!taken) {
		return;
	}
	bool polled = c->intPrev;
	RD(c->pc);
	uint16_t target = c->pc + offset;
	if ((target ^ c->pc) & 0xFF00) {
		RD((c->pc & 0xFF00) | (target & 0xFF));
#if !M6502_CMOS
		c->intPrev |= polled;
#endif
	} else {
#if !M6502_CMOS
		c->intPrev = polled;
#endif
	}
	(void) polled;
	c->pc = target;
}

#if !M6502_CMOS
// SHA, SHX, SHY and TAS store a register ANDed with the address's high byte plus one. When the
// index carries, the high byte of the address written is that product instead; when RDY held the
// cycle before the write, the high byte doesn't take part.
static inline void M6502_NAME(StoreHigh)(M6502_BUS* m, struct M6502* c, uint16_t base, uint8_t index, uint8_t r) {
	uint16_t ea = base + index;
	uint8_t high = (base >> 8) + 1;
	uint8_t v = c->held ? r : r & high;
	if ((ea ^ base) & 0xFF00) {
		ea = (ea & 0xFF) | (uint16_t) (r & high) << 8;
	}
	c->held = false;
	WR(ea, v);
}

static inline uint16_t M6502_NAME(Base)(M6502_BUS* m, struct M6502* c, uint8_t index) {
	uint16_t base = RD(c->pc++);
	base |= RD(c->pc++) << 8;
	c->held = false;
	RD((base & 0xFF00) | ((base + index) & 0xFF));
	return base;
}
#endif

// Read-modify-write: the NMOS chip writes the old value back while it works, the 65SC02 reads again
#if M6502_CMOS
#define RMW(op) do { uint8_t v = RDD(ea); RDD(ea); v = M6502_NAME(op)(c, v); WR(ea, v); } while (0)
#else
#define RMW(op) do { uint8_t v = RDD(ea); WR(ea, v); v = M6502_NAME(op)(c, v); WR(ea, v); } while (0)
#endif

#define A_IMM (ea = c->pc++, imm = true)
#define A_ZP (ea = RD(c->pc++))
#define A_ZPX (ea = RD(c->pc++), RDD(ea), ea = (uint8_t) (ea + c->x))
#define A_ZPY (ea = RD(c->pc++), RDD(ea), ea = (uint8_t) (ea + c->y))
#define A_ABS (ea = RD(c->pc++), ea |= RD(c->pc++) << 8)
#define A_ABX (ea = M6502_NAME(Indexed)(m, c, c->x, false))
#define A_ABY (ea = M6502_NAME(Indexed)(m, c, c->y, false))
#define A_ABXW (ea = M6502_NAME(Indexed)(m, c, c->x, true))
#define A_ABYW (ea = M6502_NAME(Indexed)(m, c, c->y, true))
#define A_IZX (ea = M6502_NAME(IndirectX)(m, c))
#define A_IZY (ea = M6502_NAME(IndirectY)(m, c, false))
#define A_IZYW (ea = M6502_NAME(IndirectY)(m, c, true))
// 65SC02: (zp)
#define A_IZP (ea = RD(c->pc++), tmp = RDD(ea), ea = tmp | RD((uint8_t) (ea + 1)) << 8)

#define OP_ORA (c->a |= RDD(ea), SETNZ(c->a))
#define OP_AND (c->a &= RDD(ea), SETNZ(c->a))
#define OP_EOR (c->a ^= RDD(ea), SETNZ(c->a))
#define OP_ADC M6502_NAME(Adc)(m, c, ea, RDD(ea))
#define OP_SBC M6502_NAME(Sbc)(m, c, ea, RDD(ea))
#define OP_CMP M6502_NAME(Cmp)(c, c->a, RDD(ea))
#define OP_CPX M6502_NAME(Cmp)(c, c->x, RDD(ea))
#define OP_CPY M6502_NAME(Cmp)(c, c->y, RDD(ea))
#define OP_LDA (c->a = RDD(ea), SETNZ(c->a))
#define OP_LDX (c->x = RDD(ea), SETNZ(c->x))
#define OP_LDY (c->y = RDD(ea), SETNZ(c->y))
#define OP_BIT M6502_NAME(Bit)(c, RDD(ea))
#define OP_NOP RDD(ea)

// The eight addressing modes of ORA, AND, EOR, ADC, LDA, CMP and SBC
#define ALU(base, op) \
	case base + 0x01: A_IZX; op; break; \
	case base + 0x05: A_ZP; op; break; \
	case base + 0x09: A_IMM; op; break; \
	case base + 0x0D: A_ABS; op; break; \
	case base + 0x11: A_IZY; op; break; \
	case base + 0x15: A_ZPX; op; break; \
	case base + 0x19: A_ABY; op; break; \
	case base + 0x1D: A_ABX; op; break;

// The five of ASL, LSR, ROL, ROR, INC and DEC. The 65SC02's shifts take abs,X in six cycles
// unless the page is crossed; its INC and DEC always take seven.
#if M6502_CMOS
#define A_ABX_SHIFT A_ABX
#else
#define A_ABX_SHIFT A_ABXW
#endif
#define SHIFT(base, op, abx) \
	case base + 0x06: A_ZP; RMW(op); break; \
	case base + 0x0E: A_ABS; RMW(op); break; \
	case base + 0x16: A_ZPX; RMW(op); break; \
	case base + 0x1E: abx; RMW(op); break;

#if !M6502_CMOS
#define OP_SLO(v) (v = M6502_NAME(Asl)(c, v), c->a |= v, SETNZ(c->a))
#define OP_RLA(v) (v = M6502_NAME(Rol)(c, v), c->a &= v, SETNZ(c->a))
#define OP_SRE(v) (v = M6502_NAME(Lsr)(c, v), c->a ^= v, SETNZ(c->a))
#define OP_RRA(v) (v = M6502_NAME(Ror)(c, v), M6502_NAME(Adc)(m, c, ea, v))
#define OP_DCP(v) (v--, M6502_NAME(Cmp)(c, c->a, v))
#define OP_ISC(v) (v++, M6502_NAME(Sbc)(m, c, ea, v))
#define RMW2(op) do { uint8_t v = RDD(ea); WR(ea, v); op(v); WR(ea, v); } while (0)
// The seven modes of the undocumented read-modify-write group
#define UNDOC(base, op) \
	case base + 0x03: A_IZX; RMW2(op); break; \
	case base + 0x07: A_ZP; RMW2(op); break; \
	case base + 0x0F: A_ABS; RMW2(op); break; \
	case base + 0x13: A_IZYW; RMW2(op); break; \
	case base + 0x17: A_ZPX; RMW2(op); break; \
	case base + 0x1B: A_ABYW; RMW2(op); break; \
	case base + 0x1F: A_ABXW; RMW2(op); break;
#endif

// Runs one instruction, or the interrupt the last one's polling found.
static void M6502_NAME(Step)(M6502_BUS* m, struct M6502* c) {
	if (c->jammed) {
		RD(0xFFFF);
		return;
	}
	if (c->intPrev) {
		M6502_NAME(Interrupt)(m, c, false);
		return;
	}
	if (c->waiting) {
		if (!c->irq && !c->nmi) {
			RD(c->pc);
			return;
		}
		c->waiting = false;
	}
	uint16_t ea;
	uint16_t tmp;
	bool imm = false;
	(void) tmp;
	uint8_t opcode = RD(c->pc++);
	switch (opcode) {
	ALU(0x00, OP_ORA)
	ALU(0x20, OP_AND)
	ALU(0x40, OP_EOR)
	ALU(0x60, OP_ADC)
	ALU(0xA0, OP_LDA)
	ALU(0xC0, OP_CMP)
	ALU(0xE0, OP_SBC)
	SHIFT(0x00, Asl, A_ABX_SHIFT)
	SHIFT(0x20, Rol, A_ABX_SHIFT)
	SHIFT(0x40, Lsr, A_ABX_SHIFT)
	SHIFT(0x60, Ror, A_ABX_SHIFT)
	SHIFT(0xC0, Dec, A_ABXW)
	SHIFT(0xE0, Inc, A_ABXW)

	case 0x81: A_IZX; WR(ea, c->a); break;
	case 0x85: A_ZP; WR(ea, c->a); break;
	case 0x8D: A_ABS; WR(ea, c->a); break;
	case 0x91: A_IZYW; WR(ea, c->a); break;
	case 0x95: A_ZPX; WR(ea, c->a); break;
	case 0x99: A_ABYW; WR(ea, c->a); break;
	case 0x9D: A_ABXW; WR(ea, c->a); break;
	case 0x86: A_ZP; WR(ea, c->x); break;
	case 0x8E: A_ABS; WR(ea, c->x); break;
	case 0x96: A_ZPY; WR(ea, c->x); break;
	case 0x84: A_ZP; WR(ea, c->y); break;
	case 0x8C: A_ABS; WR(ea, c->y); break;
	case 0x94: A_ZPX; WR(ea, c->y); break;

	case 0xA2: A_IMM; OP_LDX; break;
	case 0xA6: A_ZP; OP_LDX; break;
	case 0xAE: A_ABS; OP_LDX; break;
	case 0xB6: A_ZPY; OP_LDX; break;
	case 0xBE: A_ABY; OP_LDX; break;
	case 0xA0: A_IMM; OP_LDY; break;
	case 0xA4: A_ZP; OP_LDY; break;
	case 0xAC: A_ABS; OP_LDY; break;
	case 0xB4: A_ZPX; OP_LDY; break;
	case 0xBC: A_ABX; OP_LDY; break;

	case 0xE0: A_IMM; OP_CPX; break;
	case 0xE4: A_ZP; OP_CPX; break;
	case 0xEC: A_ABS; OP_CPX; break;
	case 0xC0: A_IMM; OP_CPY; break;
	case 0xC4: A_ZP; OP_CPY; break;
	case 0xCC: A_ABS; OP_CPY; break;
	case 0x24: A_ZP; OP_BIT; break;
	case 0x2C: A_ABS; OP_BIT; break;

	case 0x0A: RD(c->pc); c->a = M6502_NAME(Asl)(c, c->a); break;
	case 0x2A: RD(c->pc); c->a = M6502_NAME(Rol)(c, c->a); break;
	case 0x4A: RD(c->pc); c->a = M6502_NAME(Lsr)(c, c->a); break;
	case 0x6A: RD(c->pc); c->a = M6502_NAME(Ror)(c, c->a); break;

	case 0x10: M6502_NAME(Branch)(m, c, !(c->p & FLAG_N)); break;
	case 0x30: M6502_NAME(Branch)(m, c, c->p & FLAG_N); break;
	case 0x50: M6502_NAME(Branch)(m, c, !(c->p & FLAG_V)); break;
	case 0x70: M6502_NAME(Branch)(m, c, c->p & FLAG_V); break;
	case 0x90: M6502_NAME(Branch)(m, c, !(c->p & FLAG_C)); break;
	case 0xB0: M6502_NAME(Branch)(m, c, c->p & FLAG_C); break;
	case 0xD0: M6502_NAME(Branch)(m, c, !(c->p & FLAG_Z)); break;
	case 0xF0: M6502_NAME(Branch)(m, c, c->p & FLAG_Z); break;

	case 0x18: RD(c->pc); c->p &= ~FLAG_C; break;
	case 0x38: RD(c->pc); c->p |= FLAG_C; break;
	case 0x58: RD(c->pc); c->p &= ~FLAG_I; break;
	case 0x78: RD(c->pc); c->p |= FLAG_I; break;
	case 0xB8: RD(c->pc); c->p &= ~FLAG_V; break;
	case 0xD8: RD(c->pc); c->p &= ~FLAG_D; break;
	case 0xF8: RD(c->pc); c->p |= FLAG_D; break;

	case 0xAA: RD(c->pc); c->x = c->a; SETNZ(c->x); break;
	case 0xA8: RD(c->pc); c->y = c->a; SETNZ(c->y); break;
	case 0x8A: RD(c->pc); c->a = c->x; SETNZ(c->a); break;
	case 0x98: RD(c->pc); c->a = c->y; SETNZ(c->a); break;
	case 0xBA: RD(c->pc); c->x = c->s; SETNZ(c->x); break;
	case 0x9A: RD(c->pc); c->s = c->x; break;
	case 0xE8: RD(c->pc); c->x++; SETNZ(c->x); break;
	case 0xC8: RD(c->pc); c->y++; SETNZ(c->y); break;
	case 0xCA: RD(c->pc); c->x--; SETNZ(c->x); break;
	case 0x88: RD(c->pc); c->y--; SETNZ(c->y); break;
	case 0xEA: RD(c->pc); break;

	case 0x48: RD(c->pc); PUSH(c->a); break;
	case 0x08: RD(c->pc); PUSH(c->p | FLAG_B | FLAG_U); break;
	case 0x68: RD(c->pc); RD(0x100 | c->s); c->a = PULL(); SETNZ(c->a); break;
	case 0x28: RD(c->pc); RD(0x100 | c->s); tmp = PULL(); c->p = (tmp & ~FLAG_B) | FLAG_U; break;

	case 0x00: M6502_NAME(Interrupt)(m, c, true); break;
	case 0x40:
		RD(c->pc);
		RD(0x100 | c->s);
		tmp = PULL();
		c->p = (tmp & ~FLAG_B) | FLAG_U;
		c->pc = PULL();
		c->pc |= PULL() << 8;
		break;
	case 0x60:
		RD(c->pc);
		RD(0x100 | c->s);
		c->pc = PULL();
		c->pc |= PULL() << 8;
		RD(c->pc++);
		break;
	case 0x20:
		ea = RD(c->pc++);
		RD(0x100 | c->s);
		PUSH(c->pc >> 8);
		PUSH(c->pc);
		c->pc = ea | RD(c->pc) << 8;
		break;
	case 0x4C: A_ABS; c->pc = ea; break;
	case 0x6C:
		A_ABS;
#if M6502_CMOS
		// The 65C02 takes a cycle to carry into the pointer's high byte
		tmp = RDD(ea);
		RD((ea & 0xFF00) | ((ea + 1) & 0xFF));
		c->pc = tmp | RD(ea + 1) << 8;
#else
		tmp = RDD(ea);
		c->pc = tmp | RD((ea & 0xFF00) | ((ea + 1) & 0xFF)) << 8;
#endif
		break;

#if !M6502_CMOS
	UNDOC(0x00, OP_SLO)
	UNDOC(0x20, OP_RLA)
	UNDOC(0x40, OP_SRE)
	UNDOC(0x60, OP_RRA)
	UNDOC(0xC0, OP_DCP)
	UNDOC(0xE0, OP_ISC)

	case 0x83: A_IZX; WR(ea, c->a & c->x); break;
	case 0x87: A_ZP; WR(ea, c->a & c->x); break;
	case 0x8F: A_ABS; WR(ea, c->a & c->x); break;
	case 0x97: A_ZPY; WR(ea, c->a & c->x); break;
	case 0xA3: A_IZX; OP_LDA; c->x = c->a; break;
	case 0xA7: A_ZP; OP_LDA; c->x = c->a; break;
	case 0xAF: A_ABS; OP_LDA; c->x = c->a; break;
	case 0xB3: A_IZY; OP_LDA; c->x = c->a; break;
	case 0xB7: A_ZPY; OP_LDA; c->x = c->a; break;
	case 0xBF: A_ABY; OP_LDA; c->x = c->a; break;

	case 0x0B:
	case 0x2B: A_IMM; OP_AND; SETC(c->a & 0x80); break;
	case 0x4B: A_IMM; c->a &= RDD(ea); c->a = M6502_NAME(Lsr)(c, c->a); break;
	case 0x6B: {
		// ARR: AND, then a rotate whose flags come from the adder's leftovers
		A_IMM;
		uint8_t t = c->a & RDD(ea);
		uint8_t carry = (c->p & FLAG_C) << 7;
		c->a = t >> 1 | carry;
		if (c->p & FLAG_D) {
			c->p = (c->p & ~(FLAG_N | FLAG_Z | FLAG_V)) | carry | (c->a ? 0 : FLAG_Z) | ((t ^ c->a) & 0x40);
			if ((t & 0x0F) + (t & 0x01) > 5) {
				c->a = (c->a & 0xF0) | ((c->a + 6) & 0x0F);
			}
			if ((t & 0xF0) + (t & 0x10) > 0x50) {
				c->a += 0x60;
				c->p |= FLAG_C;
			} else {
				c->p &= ~FLAG_C;
			}
		} else {
			SETNZ(c->a);
			SETC(c->a & 0x40);
			SETV((c->a ^ c->a << 1) & 0x40);
		}
		break;
	}
	// ANE and LXA: A's own outputs fight the bus; $EE is what most chips settle on
	case 0x8B: A_IMM; c->a = (c->a | 0xEE) & c->x & RDD(ea); SETNZ(c->a); break;
	case 0xAB: A_IMM; c->a = c->x = (c->a | 0xEE) & RDD(ea); SETNZ(c->a); break;
	case 0xCB: {
		A_IMM;
		uint8_t v = RDD(ea);
		uint8_t ax = c->a & c->x;
		SETC(ax >= v);
		c->x = ax - v;
		SETNZ(c->x);
		break;
	}
	case 0xEB: A_IMM; OP_SBC; break;

	case 0x93: {
		uint8_t zp = RD(c->pc++);
		uint16_t base = RD(zp);
		base |= RD((uint8_t) (zp + 1)) << 8;
		c->held = false;
		RD((base & 0xFF00) | ((base + c->y) & 0xFF));
		M6502_NAME(StoreHigh)(m, c, base, c->y, c->a & c->x);
		break;
	}
	case 0x9F: tmp = M6502_NAME(Base)(m, c, c->y); M6502_NAME(StoreHigh)(m, c, tmp, c->y, c->a & c->x); break;
	case 0x9E: tmp = M6502_NAME(Base)(m, c, c->y); M6502_NAME(StoreHigh)(m, c, tmp, c->y, c->x); break;
	case 0x9C: tmp = M6502_NAME(Base)(m, c, c->x); M6502_NAME(StoreHigh)(m, c, tmp, c->x, c->y); break;
	case 0x9B:
		tmp = M6502_NAME(Base)(m, c, c->y);
		c->s = c->a & c->x;
		M6502_NAME(StoreHigh)(m, c, tmp, c->y, c->s);
		break;
	case 0xBB: A_ABY; c->a = c->x = c->s = c->s & RDD(ea); SETNZ(c->a); break;

	case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xFA: RD(c->pc); break;
	case 0x80: case 0x82: case 0x89: case 0xC2: case 0xE2: A_IMM; OP_NOP; break;
	case 0x04: case 0x44: case 0x64: A_ZP; OP_NOP; break;
	case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4: A_ZPX; OP_NOP; break;
	case 0x0C: A_ABS; OP_NOP; break;
	case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC: A_ABX; OP_NOP; break;

	default:
		// The jam opcodes: the chip stops fetching until it is reset
		RD(c->pc);
		RD(0xFFFF);
		RD(0xFFFE);
		RD(0xFFFE);
		c->jammed = true;
		break;
#else
	case 0x12: A_IZP; OP_ORA; break;
	case 0x32: A_IZP; OP_AND; break;
	case 0x52: A_IZP; OP_EOR; break;
	case 0x72: A_IZP; OP_ADC; break;
	case 0x92: A_IZP; WR(ea, c->a); break;
	case 0xB2: A_IZP; OP_LDA; break;
	case 0xD2: A_IZP; OP_CMP; break;
	case 0xF2: A_IZP; OP_SBC; break;

	case 0x89: A_IMM; c->p = (c->p & ~FLAG_Z) | (c->a & RDD(ea) ? 0 : FLAG_Z); break;
	case 0x34: A_ZPX; OP_BIT; break;
	case 0x3C: A_ABX; OP_BIT; break;
	case 0x1A: RD(c->pc); c->a++; SETNZ(c->a); break;
	case 0x3A: RD(c->pc); c->a--; SETNZ(c->a); break;
	case 0x80: M6502_NAME(Branch)(m, c, true); break;
	case 0x7C:
		ea = RD(c->pc++);
		ea |= RD(c->pc) << 8;
		RD(c->pc - 1);
		ea += c->x;
		tmp = RDD(ea);
		c->pc = tmp | RD(ea + 1) << 8;
		break;

	case 0xDA: RD(c->pc); PUSH(c->x); break;
	case 0x5A: RD(c->pc); PUSH(c->y); break;
	case 0xFA: RD(c->pc); RD(0x100 | c->s); c->x = PULL(); SETNZ(c->x); break;
	case 0x7A: RD(c->pc); RD(0x100 | c->s); c->y = PULL(); SETNZ(c->y); break;

	case 0x64: A_ZP; WR(ea, 0); break;
	case 0x74: A_ZPX; WR(ea, 0); break;
	case 0x9C: A_ABS; WR(ea, 0); break;
	case 0x9E: A_ABXW; WR(ea, 0); break;

	// TSB and TRB: Z from A AND memory, then A's bits set or cleared in memory
	case 0x04: A_ZP; tmp = RDD(ea); RDD(ea); c->p = (c->p & ~FLAG_Z) | (c->a & tmp ? 0 : FLAG_Z); WR(ea, tmp | c->a); break;
	case 0x0C: A_ABS; tmp = RDD(ea); RDD(ea); c->p = (c->p & ~FLAG_Z) | (c->a & tmp ? 0 : FLAG_Z); WR(ea, tmp | c->a); break;
	case 0x14: A_ZP; tmp = RDD(ea); RDD(ea); c->p = (c->p & ~FLAG_Z) | (c->a & tmp ? 0 : FLAG_Z); WR(ea, tmp & ~c->a); break;
	case 0x1C: A_ABS; tmp = RDD(ea); RDD(ea); c->p = (c->p & ~FLAG_Z) | (c->a & tmp ? 0 : FLAG_Z); WR(ea, tmp & ~c->a); break;

	// The unused opcodes are NOPs of several lengths
	case 0x02: case 0x22: case 0x42: case 0x62: case 0x82: case 0xC2: case 0xE2: A_IMM; OP_NOP; break;
	case 0x44: A_ZP; OP_NOP; break;
	case 0x54: case 0xD4: case 0xF4: A_ZPX; OP_NOP; break;
	case 0x5C: case 0xDC: case 0xFC: RD(c->pc++); RD(c->pc++); RD(c->pc - 1); break;
#if M6502_CMOS >= 2
	// RMB and SMB: a bit of a zero page byte cleared or set
	case 0x07: case 0x17: case 0x27: case 0x37: case 0x47: case 0x57: case 0x67: case 0x77:
		A_ZP; tmp = RDD(ea); RDD(ea); WR(ea, tmp & ~(1 << (opcode >> 4))); break;
	case 0x87: case 0x97: case 0xA7: case 0xB7: case 0xC7: case 0xD7: case 0xE7: case 0xF7:
		A_ZP; tmp = RDD(ea); RDD(ea); WR(ea, tmp | 1 << ((opcode >> 4) - 8)); break;
	// BBR and BBS: a branch on a bit of a zero page byte
	case 0x0F: case 0x1F: case 0x2F: case 0x3F: case 0x4F: case 0x5F: case 0x6F: case 0x7F:
	case 0x8F: case 0x9F: case 0xAF: case 0xBF: case 0xCF: case 0xDF: case 0xEF: case 0xFF: {
		A_ZP;
		tmp = RDD(ea);
		RDD(ea);
		int8_t offset = (int8_t) RD(c->pc++);
		if ((tmp >> ((opcode >> 4) & 7) & 1) == opcode >> 7) {
			RD(c->pc);
			uint16_t target = c->pc + offset;
			if ((target ^ c->pc) & 0xFF00) {
				RD(c->pc);
			}
			c->pc = target;
		}
		break;
	}
#else
	// Without the bit instructions their opcodes are NOPs with their column's operands
	case 0x07: case 0x27: case 0x47: case 0x67: case 0x87: case 0xA7: case 0xC7: case 0xE7: A_ZP; OP_NOP; break;
	case 0x17: case 0x37: case 0x57: case 0x77: case 0x97: case 0xB7: case 0xD7: case 0xF7: A_ZPX; OP_NOP; break;
	case 0x0F: case 0x2F: case 0x4F: case 0x6F: case 0x8F: case 0xAF: case 0xCF: case 0xEF: RD(c->pc++); RD(c->pc++); break;
	case 0x1F: case 0x3F: case 0x5F: case 0x7F: case 0x9F: case 0xBF: case 0xDF: case 0xFF:
		RD(c->pc++); RD(c->pc++); RD(c->pc - 1); break;
#endif
#if M6502_CMOS >= 3
	// WAI stops the clock until an interrupt (taken, or just passed when I is set); STP until reset
	case 0xCB: RD(c->pc); RD(c->pc); c->waiting = true; break;
	case 0xDB: RD(c->pc); RD(c->pc); c->jammed = true; break;
#else
	case 0xCB: RD(c->pc); break;
	case 0xDB: A_ZPX; OP_NOP; break;
#endif
	default:
		// Columns 3 and B: one byte, one cycle, and no interrupt taken after it
		c->intNow = c->intPrev = false;
		break;
#endif
	}
}

#undef RD
#undef RDD
#undef WR
#undef SETNZ
#undef SETC
#undef SETV
#undef PUSH
#undef PULL
#undef RMW
#undef RMW2
#undef ALU
#undef SHIFT
#undef UNDOC
#undef A_IMM
#undef A_ZP
#undef A_ZPX
#undef A_ZPY
#undef A_ABS
#undef A_ABX
#undef A_ABY
#undef A_ABXW
#undef A_ABYW
#undef A_ABX_SHIFT
#undef A_IZX
#undef A_IZY
#undef A_IZYW
#undef A_IZP
#undef OP_ORA
#undef OP_AND
#undef OP_EOR
#undef OP_ADC
#undef OP_SBC
#undef OP_CMP
#undef OP_CPX
#undef OP_CPY
#undef OP_LDA
#undef OP_LDX
#undef OP_LDY
#undef OP_BIT
#undef OP_NOP
#undef OP_SLO
#undef OP_RLA
#undef OP_SRE
#undef OP_RRA
#undef OP_DCP
#undef OP_ISC
