/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_RIOT_H
#define ARQ_ATR_RIOT_H

#include <stdbool.h>
#include <stdint.h>

// The 6532 RIOT of the 2600 and 7800: 128 bytes of RAM, two 8-bit ports and an interval timer.

struct Riot {
	uint8_t ram[128];
	// What the outside world drives each port's pins with (1 where nothing pulls a pin low)
	uint8_t inA, inB;
	// Output latches and direction registers (1 = output)
	uint8_t outA, outB, ddrA, ddrB;
	// The timer: its value, the prescaler's cycles left before it next counts, and the interval's shift
	uint8_t timer;
	uint16_t sub;
	uint8_t shift;
	// Past zero the timer counts every cycle until it is read
	bool expired;
	// Interrupt flags: bit 7 the timer, bit 6 an edge on PA7
	uint8_t flags;
	bool timerIrq, edgeIrq, edgeRising;
	bool wrapped;
	uint8_t lastA;
	// Cycles gone by that the timer hasn't counted yet (riotPay counts them when it is looked at)
	uint32_t owed;
};

void riotReset(struct Riot* r);
// A RIOT from a save state, brought into range
void riotLoaded(struct Riot* r);
// One CPU cycle of the timer; call before the cycle's access
static inline void riotClock(struct Riot* r) {
	r->owed++;
}
static inline void riotClocks(struct Riot* r, uint32_t cycles) {
	r->owed += cycles;
}
// The I/O registers, by the address's low bits (A0-A4; RAM is the console's to map)
uint8_t riotRead(struct Riot* r, uint16_t address);
void riotWrite(struct Riot* r, uint16_t address, uint8_t value);
// The pins of each port as the outside sees them
static inline uint8_t riotPinsA(const struct Riot* r) {
	return (r->outA & r->ddrA) | (r->inA & ~r->ddrA);
}
static inline uint8_t riotPinsB(const struct Riot* r) {
	return (r->outB & r->ddrB) | (r->inB & ~r->ddrB);
}
// Tells the chip port A's input changed, for the PA7 edge detector
void riotInputA(struct Riot* r, uint8_t value);
static inline bool riotIrq(const struct Riot* r) {
	return (r->flags & 0x80 && r->timerIrq) || (r->flags & 0x40 && r->edgeIrq);
}

#endif
