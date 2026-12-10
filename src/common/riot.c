/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "riot.h"
#include "state.h"

#include <string.h>

void riotReset(struct Riot* r) {
	uint8_t inA = r->inA, inB = r->inB;
	uint8_t ram[128];
	memcpy(ram, r->ram, sizeof(ram));
	memset(r, 0, sizeof(*r));
	memcpy(r->ram, ram, sizeof(ram));
	r->inA = inA;
	r->inB = inB;
	// The timer runs from power on at the 1024 interval with whatever it held
	r->shift = 10;
	r->timer = 0xAA;
	r->sub = 1023;
	r->lastA = riotPinsA(r);
}

// The cycles owed: the prescaler never stops, counting down to 0 and starting again from the
// interval; the timer counts each time it starts again, and past zero every cycle. Whether the
// last of them wrapped the timer is what an INTIM read looks at.
static void riotPay(struct Riot* r) {
	uint32_t n = r->owed;
	if (!n) {
		return;
	}
	r->owed = 0;
	uint32_t const interval = 1u << r->shift;
	uint32_t const sub = r->sub;
	r->sub = (uint16_t) ((sub + interval - n % interval) % interval);
	uint32_t counts;
	if (r->expired) {
		counts = n;
	} else {
		// The cycle it wraps on: the prescaler's start-agains until the timer passes zero
		uint32_t wrap = sub + 1 + r->timer * interval;
		if (n < wrap) {
			uint32_t ticks = n < sub + 1 ? 0 : 1 + (n - sub - 1) / interval;
			r->timer = (uint8_t) (r->timer - ticks);
			r->wrapped = false;
			return;
		}
		r->timer = 0;
		r->expired = true;
		counts = n - wrap + 1;
	}
	if (counts > r->timer) {
		r->flags |= 0x80;
	}
	r->wrapped = (uint8_t) (r->timer - counts) == 0xFF && counts > 0;
	r->timer = (uint8_t) (r->timer - counts);
}

static void edge(struct Riot* r) {
	uint8_t now = riotPinsA(r);
	if ((now ^ r->lastA) & 0x80 && (bool) (now & 0x80) == r->edgeRising) {
		r->flags |= 0x40;
	}
	r->lastA = now;
}

void riotInputA(struct Riot* r, uint8_t value) {
	r->inA = value;
	edge(r);
}

uint8_t riotRead(struct Riot* r, uint16_t address) {
	riotPay(r);
	if (address & 4) {
		if (address & 1) {
			// INSTAT: reading clears the edge flag
			uint8_t flags = r->flags;
			r->flags &= ~0x40;
			return flags;
		}
		// INTIM: the timer goes back to its interval, and its flag clears unless it was set in
		// this very cycle
		uint8_t value = r->timer;
		if (!r->wrapped) {
			r->flags &= ~0x80;
		}
		if (!r->wrapped) {
			r->expired = false;
		}
		r->timerIrq = address & 8;
		return value;
	}
	switch (address & 3) {
	case 0:
		return riotPinsA(r);
	case 1:
		return r->ddrA;
	case 2:
		return riotPinsB(r);
	default:
		return r->ddrB;
	}
}

void riotWrite(struct Riot* r, uint16_t address, uint8_t value) {
	riotPay(r);
	if (address & 4) {
		if (address & 0x10) {
			// TIM1T, TIM8T, TIM64T, T1024T: the timer counts once right away, then every interval
			static const uint8_t shifts[4] = { 0, 3, 6, 10 };
			r->timer = value;
			r->shift = shifts[address & 3];
			r->sub = 0;
			r->expired = false;
			r->flags &= ~0x80;
			r->timerIrq = address & 8;
		} else {
			// The edge detector's setup
			r->edgeIrq = address & 2;
			r->edgeRising = address & 1;
		}
		return;
	}
	switch (address & 3) {
	case 0:
		r->outA = value;
		break;
	case 1:
		r->ddrA = value;
		break;
	case 2:
		r->outB = value;
		break;
	default:
		r->ddrB = value;
		break;
	}
	edge(r);
}

void riotLoaded(struct Riot* r) {
	// The interval is one of the four TIMxT sets; the prescaler counts within it
	if (r->shift != 0 && r->shift != 3 && r->shift != 6 && r->shift != 10) {
		r->shift = 10;
	}
	STATE_BELOW(r->sub, 1u << r->shift);
	STATE_BOOL(r->expired);
	STATE_BOOL(r->timerIrq);
	STATE_BOOL(r->edgeIrq);
	STATE_BOOL(r->edgeRising);
	STATE_BOOL(r->wrapped);
}
