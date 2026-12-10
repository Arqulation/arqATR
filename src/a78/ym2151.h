/* Copyright (c) 1997-2002 Jarek Burczynski, Ernesto Corvi; 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_YM2151_H
#define ARQ_ATR_YM2151_H

#include <stdbool.h>
#include <stdint.h>

// Yamaha's YM2151 (OPM), as in Jarek Burczynski's emulation that MAME's A7800 runs, so the two
// sound the same. Plain data throughout, so a save state is a copy of the struct: each operator's
// output goes to a slot by number rather than through a pointer.

struct Ym2151Operator {
	uint32_t phase, freq;
	int32_t dt1;
	uint32_t mul, dt1Index, dt2;
	// Where the output goes and, for each channel's M1, where the delayed sample goes
	int8_t connect, memConnect;
	int32_t memValue;
	// Channel data, kept in each channel's first operator
	uint32_t fbShift;
	int32_t fbOutCurr, fbOutPrev;
	uint32_t kc, kcIndex, pms, ams;
	uint32_t amMask, state;
	uint8_t egShAr, egSelAr;
	uint32_t tl;
	int32_t volume;
	uint8_t egShD1r, egSelD1r;
	uint32_t d1l;
	uint8_t egShD2r, egSelD2r, egShRr, egSelRr;
	uint32_t key, ks, ar, d1r, d2r, rr;
};

struct Ym2151 {
	struct Ym2151Operator op[32];
	uint32_t pan[16];
	uint32_t egCnt, egTimer;
	uint32_t lfoPhase, lfoTimer, lfoOverflow, lfoCounter, lfoCounterAdd;
	uint8_t lfoWsel, amd;
	int8_t pmd;
	uint32_t lfa;
	int32_t lfp;
	uint8_t test, ct;
	uint32_t noise, noiseRng, noiseP, noiseF;
	uint32_t csmReq, irqEnable, status;
	uint8_t connect[8];
	uint32_t timerAIndex, timerBIndex;
	// The chip clocks until each timer overflows, 0 when stopped
	uint32_t timerALeft, timerBLeft;
	uint8_t lastReg;
	// Clocks into the sample being made (64 to a sample)
	uint8_t sub;
};

void ym2151Reset(struct Ym2151* y);
// A YM2151 from a save state, brought into range
void ym2151Loaded(struct Ym2151* y);
// A0 low: the register number; high: its data
void ym2151Write(struct Ym2151* y, int a0, uint8_t value);
// A0 high reads the status (timer flags); low reads $FF
uint8_t ym2151Read(const struct Ym2151* y, int a0);
// Runs up to *clocks chip clocks, stopping at the end of a sample: true with that sample's level
// (both outputs together) when one is made; *clocks keeps what is left
bool ym2151Run(struct Ym2151* y, uint32_t* clocks, int* sample);

#endif
