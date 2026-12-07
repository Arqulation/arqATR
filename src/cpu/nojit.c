/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Without a recompiler, for hosts that have no backend: every instruction runs on the interpreter.

#include "cpu/jit.h"

struct Jit* jitCreate(const struct JitConsole* console) {
	return NULL;
}

void jitDestroy(struct Jit* jit) {
}

bool jitRun(struct Jit* jit) {
	return false;
}

void jitWritten(struct Jit* jit, uint32_t address, uint32_t size) {
}

void jitForget(struct Jit* jit, uint16_t address, const uint8_t* host) {
}

const uint8_t* jitCodeMap(const struct Jit* jit) {
	return NULL;
}

void jitFlush(struct Jit* jit) {
}

void jitReloading(struct Jit* jit, const uint8_t* now, const uint8_t* incoming, size_t size) {
}

void jitMemory(struct Jit* jit, uint32_t ramTop, int saving) {
}

void jitMapChunk(struct Jit* jit, unsigned chunk, const uint8_t* read, uint8_t* write, bool code) {
}
