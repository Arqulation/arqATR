/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// cputest [programs] [first seed] [ticks between comparisons]: random 6502 programs on the interpreter and in blocks (whichever
// backend this was built with), side by side: registers, memory, clock and every I/O access must
// come out the same. The programs change their own code, switch banks and are interrupted.

#include "cpu/jit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	CMOS = 1,
	// The console maps its memory: I/O at 0x1000-0x17FF, a bank of ROM at 0x2000-0x3FFF
	MAPPED = 2,
	AT_DEADLINE = 4,
	// The first 128 bytes of the zero page and of the stack page are I/O too
	LOW_IO = 8,
	WITH_BUS = 16,
	IO_DUE = 32,
	ACCESS_TICKS = 3,
	LOG_SIZE = 4096,
};

struct Machine {
	struct M6502 cpu;
	uint8_t ram[0x10000];
	uint8_t rom[4][0x2000];
	int bank;
	uint64_t ticks, stop, event;
	uint32_t seed, accesses;
	bool open;
	uint8_t bus;
	int config;
	struct Jit* jit;
	const uint8_t* map;
	// The I/O accesses since the last comparison, and the instruction on the interpreter now
	int logged;
	struct Access {
		uint64_t ticks;
		uint32_t what;
		uint16_t pc;
	} log[LOG_SIZE];
};

static bool isIo(const struct Machine* m, uint16_t a) {
	return m->config & MAPPED ? (a >= 0x1000 && a < 0x1800) || (m->config & LOW_IO && a < 0x200 && !(a & 0x80)) : a >= 0xFC00;
}

static uint32_t next(uint32_t* seed) {
	*seed = *seed * 1664525u + 1013904223u;
	return *seed >> 8;
}

static void note(struct Machine* m, uint32_t what) {
	if (m->logged < LOG_SIZE) {
		m->log[m->logged++] = (struct Access) { m->ticks, what, m->cpu.pc };
	}
	m->accesses = (m->accesses ^ what ^ (uint32_t) m->ticks * 31) * 16777619u;
}

static uint8_t peek(struct Machine* m, uint16_t a) {
	uint8_t value;
	if (isIo(m, a)) {
		// Where the console gives a RAM top, the 6502's own useless reads needn't be made, nor its
		// fetches from I/O anywhere (or of the byte after an instruction)
		bool const fetch = a == (uint16_t) (m->cpu.pc - 1);
		if (m->config & MAPPED && !fetch && a != m->cpu.pc) {
			note(m, a);
		}
		value = fetch ? (uint8_t) (a * 5) : a & 1 && m->config & WITH_BUS ? m->bus : (uint8_t) (m->ticks * 7 + a);
	} else if (m->config & MAPPED && a >= 0x2000 && a < 0x4000) {
		value = m->rom[m->bank][a - 0x2000];
	} else {
		value = m->ram[a];
	}
	m->bus = value;
	return value;
}

static uint8_t fetchRead(struct Machine* m, uint16_t a) {
	bool const fetch = a == (uint16_t) (m->cpu.pc - 1);
	m->ticks += ACCESS_TICKS - (m->config & CMOS && fetch && m->open && (a & 15));
	m->open = fetch;
	return peek(m, a);
}

static uint8_t dataRead(void* console, uint16_t a) {
	struct Machine* m = console;
	m->ticks += ACCESS_TICKS;
	m->open = false;
	return peek(m, a);
}

static void showBank(struct Machine* m) {
	for (unsigned chunk = 0x2000 >> JIT_CHUNK_SHIFT; m->jit && chunk < 0x4000 >> JIT_CHUNK_SHIFT; chunk++) {
		jitMapChunk(m->jit, chunk, m->rom[m->bank] + ((chunk << JIT_CHUNK_SHIFT) - 0x2000), NULL, true);
	}
}

static void dataWrite(void* console, uint16_t a, uint8_t value) {
	struct Machine* m = console;
	m->ticks += ACCESS_TICKS;
	m->open = false;
	m->bus = value;
	if (isIo(m, a)) {
		note(m, a | (uint32_t) value << 16);
		if (a & 2) {
			m->cpu.irq = 0;
		}
		if (a & 4) {
			m->event = m->ticks + value;
		}
		if (m->config & MAPPED && (a & 0x38) == 0x38) {
			m->bank = value & 3;
			showBank(m);
		}
	} else if (!(m->config & MAPPED && a >= 0x2000 && a < 0x4000)) {
		m->ram[a] = value;
		if (m->map && m->map[a]) {
			jitWritten(m->jit, a, 1);
		}
	}
}

#define M6502_BUS struct Machine
#define M6502_RD(m, a) fetchRead(m, a)
#define M6502_RD_DATA(m, a) dataRead(m, a)
#define M6502_WR(m, a, v) dataWrite(m, a, v)
#define M6502_NAME(x) nmos##x
#define M6502_CMOS 0
#include "cpu/m6502.inc"
#undef M6502_NAME
#undef M6502_CMOS
#define M6502_NAME(x) cmos##x
#define M6502_CMOS 1
#include "cpu/m6502.inc"

static void step(void* console) {
	struct Machine* m = console;
	if (m->config & CMOS) {
		cmosStep(m, &m->cpu);
	} else {
		nmosStep(m, &m->cpu);
	}
}

static void events(struct Machine* m) {
	while (m->ticks >= m->event) {
		uint32_t const r = next(&m->seed);
		if (r & 7) {
			m->cpu.irq = !m->cpu.irq;
		} else {
			m->cpu.nmi = true;
		}
		m->event += 40 + (r >> 4) % 900;
	}
}

static uint64_t due(void* console, bool* leave) {
	struct Machine* m = console;
	events(m);
	*leave = m->ticks >= m->stop;
	return m->event < m->stop ? m->event : m->stop;
}

static uint64_t ioDue(void* console) {
	const struct Machine* m = console;
	return m->event < m->stop ? m->event : m->stop;
}

static void runTo(struct Machine* m, uint64_t stop) {
	m->stop = stop;
	while (m->ticks < stop) {
		events(m);
		if (!m->jit || !jitRun(m->jit)) {
			step(m);
		}
	}
	events(m);
}

static const uint8_t documented[] = {
	0x69, 0x65, 0x75, 0x6D, 0x7D, 0x79, 0x61, 0x71, 0x29, 0x25, 0x35, 0x2D, 0x3D, 0x39, 0x21, 0x31, 0x0A, 0x06, 0x16, 0x0E, 0x1E,
	0x90, 0xB0, 0xF0, 0x24, 0x2C, 0x30, 0xD0, 0x10, 0x50, 0x70, 0x18, 0xD8, 0x58, 0xB8, 0xC9, 0xC5, 0xD5, 0xCD, 0xDD, 0xD9, 0xC1,
	0xD1, 0xE0, 0xE4, 0xEC, 0xC0, 0xC4, 0xCC, 0xC6, 0xD6, 0xCE, 0xDE, 0xCA, 0x88, 0x49, 0x45, 0x55, 0x4D, 0x5D, 0x59, 0x41, 0x51,
	0xE6, 0xF6, 0xEE, 0xFE, 0xE8, 0xC8, 0x4C, 0x6C, 0x20, 0xA9, 0xA5, 0xB5, 0xAD, 0xBD, 0xB9, 0xA1, 0xB1, 0xA2, 0xA6, 0xB6, 0xAE,
	0xBE, 0xA0, 0xA4, 0xB4, 0xAC, 0xBC, 0x4A, 0x46, 0x56, 0x4E, 0x5E, 0xEA, 0x09, 0x05, 0x15, 0x0D, 0x1D, 0x19, 0x01, 0x11, 0x48,
	0x08, 0x68, 0x28, 0x2A, 0x26, 0x36, 0x2E, 0x3E, 0x6A, 0x66, 0x76, 0x6E, 0x7E, 0x40, 0x60, 0xE9, 0xE5, 0xF5, 0xED, 0xFD, 0xF9,
	0xE1, 0xF1, 0x38, 0xF8, 0x78, 0x85, 0x95, 0x8D, 0x9D, 0x99, 0x81, 0x91, 0x86, 0x96, 0x8E, 0x84, 0x94, 0x8C, 0xAA, 0xA8, 0xBA,
	0x8A, 0x9A, 0x98, 0x20, 0x60, 0x60,
};
// The 65C02's own
static const uint8_t added[] = {
	0x12, 0x32, 0x52, 0x72, 0x92, 0xB2, 0xD2, 0xF2, 0x1A, 0x3A, 0x34, 0x3C, 0x64, 0x74, 0x9C, 0x9E, 0xDA, 0xFA, 0x5A, 0x7A, 0x80,
	0x7C, 0x04, 0x0C, 0x14, 0x1C, 0x89,
};

// Code and its operands: mostly near where they can do something
static void program(uint8_t* to, uint32_t size, uint32_t base, int config, uint32_t* seed) {
	for (uint32_t i = 0; i + 3 <= size;) {
		uint32_t r = next(seed);
		uint8_t o = r % 64 == 0 ? (uint8_t) (r >> 8) : documented[(r >> 6) % sizeof(documented)];
		if (config & CMOS && (r >> 14) % 8 == 0) {
			o = added[next(seed) % sizeof(added)];
		}
		if (!(config & CMOS) && (o & 0x1F) == 0x12) {
			o = 0xEA;
		}
		r = next(seed);
		uint32_t address;
		switch (r % 10) {
		case 0:
		case 1:
			address = r >> 4 & 0x1FF;
			break;
		case 2:
			address = (config & MAPPED ? 0x1000 : 0xFC00) + (r >> 4 & 0x3FF);
			break;
		case 3:
			address = base + i + (r >> 4 & 0x7F) - 0x40;
			break;
		case 4:
			address = 0x2000 + (r >> 4 & 0x1FFF);
			break;
		case 5:
			address = r >> 4;
			break;
		default:
			address = 0x200 + (r >> 4) % 0xE00;
			break;
		}
		bool const jump = o == 0x4C || o == 0x20;
		if (jump) {
			address = (r & 1 ? 0x2000 + (r >> 4 & 0x1FFF) : 0x4000 + (r >> 4 & 0x3FFF));
		}
		bool const branch = (o & 0x1F) == 0x10 || o == 0x80;
		to[i++] = o;
		to[i++] = branch ? (uint8_t) ((r >> 4) % 48 - 24) : (uint8_t) address;
		if ((o & 0x0C) == 0x0C || jump || (o & 0x1F) == 0x19) {
			to[i++] = (uint8_t) (address >> 8);
		} else if (!((o & 0x1F) == 0x10 || (o & 0x0F) < 8) && (o & 0x1F) != 9) {
			// One byte long: the operand is an instruction too
			to[i - 1] = documented[(r >> 12) % sizeof(documented)];
			i--;
		}
	}
}

static void show(const char* name, const struct Machine* m) {
	printf("  %-6s pc %04X a %02X x %02X y %02X s %02X p %02X irq %d nmi %d ticks %llu accesses %08X open %d bank %d\n", name, m->cpu.pc,
		m->cpu.a, m->cpu.x, m->cpu.y, m->cpu.s, m->cpu.p, m->cpu.irq, m->cpu.nmi, (unsigned long long) m->ticks, m->accesses, m->open,
		m->bank);
}

static bool same(const struct Machine* a, const struct Machine* b) {
	const struct M6502 *c = &a->cpu, *d = &b->cpu;
	return c->pc == d->pc && c->a == d->a && c->x == d->x && c->y == d->y && c->s == d->s && c->p == d->p && c->irq == d->irq
		&& c->nmi == d->nmi && a->ticks == b->ticks && a->accesses == b->accesses && a->bank == b->bank && a->event == b->event
		&& (a->config & MAPPED || a->open == b->open) && !memcmp(a->ram, b->ram, sizeof(a->ram));
}

static void start(struct Machine* m) {
	struct JitConsole const io = {
		.console = m,
		.cpu = &m->cpu,
		.ticks = &m->ticks,
		.ram = m->ram,
		.ramTop = 0xFC00,
		.cmos = m->config & CMOS ? 1 : 0,
		.accessTicks = ACCESS_TICKS,
		.saving = m->config & CMOS ? 1 : 0,
		.mask = 15,
		.open = &m->open,
		.stepAtDeadline = m->config & AT_DEADLINE,
		.bus = m->config & WITH_BUS ? &m->bus : NULL,
		.step = step,
		.due = due,
		.read = dataRead,
		.write = dataWrite,
		.ioDue = m->config & IO_DUE ? ioDue : NULL,
	};
	m->jit = jitCreate(&io);
	m->map = m->jit ? jitCodeMap(m->jit) : NULL;
	if (m->jit && m->config & MAPPED) {
		for (unsigned chunk = 0; chunk < JIT_CHUNKS; chunk++) {
			unsigned const a = chunk << JIT_CHUNK_SHIFT;
			if (a < 0x2000 || a >= 0x4000) {
				bool const io2 = isIo(m, (uint16_t) a);
				jitMapChunk(m->jit, chunk, io2 ? NULL : m->ram + a, io2 ? NULL : m->ram + a, !io2);
			}
		}
		showBank(m);
	}
}

int main(int argc, char** argv) {
	static struct Machine plain, blocks;
	static const int configs[] = { CMOS, CMOS | IO_DUE, 0, MAPPED, MAPPED | AT_DEADLINE | WITH_BUS, MAPPED | LOW_IO | WITH_BUS,
		MAPPED | WITH_BUS | IO_DUE, MAPPED | LOW_IO | AT_DEADLINE };
	int const count = argc > 1 ? atoi(argv[1]) : 2000;
	uint32_t const first = argc > 2 ? (uint32_t) strtoul(argv[2], NULL, 0) : 1;
	uint64_t const every = argc > 3 ? strtoull(argv[3], NULL, 0) : 1700;
	uint32_t total = 0;
	int bad = 0, n = 0;
	for (; n < count && bad < 5; n++) {
		uint32_t seed = (first + (uint32_t) n) * 2654435761u;
		memset(&plain, 0, sizeof(plain));
		plain.config = configs[(first + (uint32_t) n) % (sizeof(configs) / sizeof(configs[0]))];
		program(plain.ram, sizeof(plain.ram), 0, plain.config, &seed);
		for (int b = 0; b < 4; b++) {
			program(plain.rom[b], sizeof(plain.rom[b]), 0x2000, plain.config, &seed);
		}
		plain.cpu.pc = (uint16_t) (0x4000 + next(&seed) % 0x4000);
		plain.cpu.s = (uint8_t) next(&seed);
		plain.cpu.p = FLAG_U | (next(&seed) & FLAG_I);
		plain.ram[0xFFFB] = plain.ram[0xFFFF] = 0x45;
		plain.event = 500;
		plain.seed = seed;
		blocks = plain;
		start(&blocks);
		if (!blocks.jit) {
			puts("no blocks in this build");
			return 2;
		}
		for (uint64_t stop = every; stop <= 12 * 1700; stop += every) {
			struct M6502 const before = plain.cpu;
			plain.logged = blocks.logged = 0;
			runTo(&plain, stop);
			runTo(&blocks, stop);
			if (!same(&plain, &blocks)) {
				printf("seed %u config %d differs by tick %llu\n", first + (uint32_t) n, plain.config, (unsigned long long) stop);
				printf("  from   pc %04X a %02X x %02X y %02X s %02X p %02X irq %d:", before.pc, before.a, before.x, before.y, before.s, before.p,
					before.irq);
				for (int i = 0; i < 12; i++) {
					uint16_t const a = (uint16_t) (before.pc + i);
					printf(" %02X", plain.config & MAPPED && a >= 0x2000 && a < 0x4000 ? plain.rom[plain.bank][a - 0x2000] : plain.ram[a]);
				}
				puts("");
				show("plain", &plain);
				show("blocks", &blocks);
				for (int i = 0; i < plain.logged || i < blocks.logged; i++) {
					const struct Access *a = &plain.log[i], *b = &blocks.log[i];
					if (i >= plain.logged || i >= blocks.logged || a->ticks != b->ticks || a->what != b->what) {
						printf("  access %d: %06X at %llu (pc %04X), %06X at %llu\n", i, a->what, (unsigned long long) a->ticks, a->pc,
							b->what, (unsigned long long) b->ticks);
						for (int k = -6; k < 3; k++) {
							printf(" %02X", plain.ram[(uint16_t) (a->pc + k)]);
						}
						puts("");
						break;
					}
				}
				for (int i = 0, shown = 0; i < 0x10000 && shown < 4; i++) {
					if (plain.ram[i] != blocks.ram[i]) {
						printf("  memory %04X: %02X %02X\n", i, plain.ram[i], blocks.ram[i]);
						shown++;
					}
				}
				bad++;
				break;
			}
		}
		total = (total ^ plain.accesses ^ plain.cpu.pc) * 16777619u;
		jitDestroy(blocks.jit);
	}
	printf("%d programs run, %d differ, %08X\n", n, bad, total);
	return bad != 0;
}
