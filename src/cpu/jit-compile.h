/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_JIT_COMPILE_H
#define ARQ_ATR_JIT_COMPILE_H

#include "cpu/jit-internal.h"

#include <stdlib.h>

// The parts of compiling a block that don't depend on the host CPU.
//
// N and Z are kept apart from P, as a byte they come from: N is its bit 7, Z set when it is 0. That
// is a register's own value after most instructions, so they cost nothing until something reads
// them. BIT's flags, and P's when compiled code starts, are in the same form with bit 8 for N set
// alongside a zero byte (jit.c: nzOfP); bits 7 and 8 together are N.

// Whether a block ends after the instruction.
static inline bool jitEndsBlock(const struct Inst* in) {
	switch (in->kind) {
	case K_STEP_JUMP:
	case K_JMP:
	case K_JSR:
	case K_RTS:
		return true;
	case K_BRANCH:
		// Past a branch may be data (behind one that is always taken), which the game writes to
		return true;
	default:
		return false;
	}
}

// Whether it writes to memory
static inline bool jitWrites(const struct Inst* in) {
	return in->kind == K_STORE || in->kind == K_PUSH || in->kind == K_PHP || in->kind == K_JSR
		|| (in->kind >= K_ASL && in->kind <= K_DEC && in->mode != M_ACC && in->mode != M_IMP);
}

// Whether the instruction after it may come next (a branch not taken)
static inline bool jitFallsThrough(const struct Inst* in) {
	return !jitEndsBlock(in) || (in->kind == K_BRANCH && in->cond != C_ALWAYS);
}

#endif
