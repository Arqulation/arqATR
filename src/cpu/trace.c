/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "cpu/trace.h"

// The interpreter run on a bus that only records, so the recompiler counts an instruction's
// accesses exactly as the interpreter makes them.

static inline uint8_t traceRead(struct Trace* t, uint16_t address) {
	if (t->count < TRACE_MAX) {
		t->address[t->count] = address;
		t->fetch[t->count] = address == (uint16_t) (t->cpu.pc - 1);
		t->write[t->count] = false;
	}
	t->count++;
	uint16_t at = address - t->at;
	return at < 3 ? t->bytes[at] : t->data;
}

static inline uint8_t traceData(struct Trace* t, uint16_t address) {
	uint8_t value = traceRead(t, address);
	if (t->count <= TRACE_MAX) {
		t->fetch[t->count - 1] = false;
	}
	return value;
}

static inline void traceWrite(struct Trace* t, uint16_t address, uint8_t value) {
	if (t->count < TRACE_MAX) {
		t->address[t->count] = address;
		t->fetch[t->count] = false;
		t->write[t->count] = true;
	}
	t->count++;
}

#define M6502_BUS struct Trace
#define M6502_RD(m, a) traceRead(m, a)
#define M6502_RD_DATA(m, a) traceData(m, a)
#define M6502_WR(m, a, v) traceWrite(m, a, v)
#define M6502_NAME(x) traceNmos##x
#define M6502_CMOS 0
#include "cpu/m6502.inc"
#undef M6502_NAME
#undef M6502_CMOS
#define M6502_NAME(x) traceCmos##x
#define M6502_CMOS 1
#include "cpu/m6502.inc"

void traceRun(struct Trace* t, int cmos) {
	t->count = 0;
	t->at = t->cpu.pc;
	if (cmos) {
		traceCmosStep(t, &t->cpu);
	} else {
		traceNmosStep(t, &t->cpu);
	}
}
