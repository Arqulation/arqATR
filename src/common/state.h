/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_STATE_H
#define ARQ_ATR_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// A save state can come from a file or a netplay host. Each console copies one into a scratch
// machine first, brings every field that picks from a table, sets a shift, divides or counts toward
// a value it waits for into the range the machine can give it, refuses one for another machine or
// game, and only then takes it. The checks run once per load and change nothing in a state the
// console saved itself.

// A bool as the state has it: any byte but 0 is true
#define STATE_BOOL(b) \
	do { \
		uint8_t stateByte_; \
		memcpy(&stateByte_, &(b), 1); \
		(b) = stateByte_ != 0; \
	} while (0)

// A value kept below a limit (its last value)
#define STATE_BELOW(v, limit) \
	do { \
		if ((v) >= (limit)) { \
			(v) = (limit) - 1; \
		} \
	} while (0)

// A signed value kept within lo..hi
#define STATE_WITHIN(v, lo, hi) \
	do { \
		if ((v) < (lo)) { \
			(v) = (lo); \
		} else if ((v) > (hi)) { \
			(v) = (hi); \
		} \
	} while (0)

// What a state leaves out of the start of a console's struct: memory the game's board doesn't have,
// and what is made again before it is read. Holes come in the order they lie in the struct.
struct StateHole {
	size_t at, size;
};

// The bytes of a state: the struct's first `whole` bytes less the holes
static inline size_t stateKeptSize(size_t whole, const struct StateHole* holes, int count) {
	for (int i = 0; i < count; i++) {
		whole -= holes[i].size;
	}
	return whole;
}

static inline void stateKeptSave(uint8_t* state, const void* console, size_t whole, const struct StateHole* holes,
	int count) {
	size_t from = 0;
	for (int i = 0; i <= count; i++) {
		size_t const to = i < count ? holes[i].at : whole;
		memcpy(state, (const uint8_t*) console + from, to - from);
		state += to - from;
		from = i < count ? to + holes[i].size : whole;
	}
}

// Clears what a state holds of the struct's bytes at `at`, outside the holes: a pointer, which loading
// takes from the live console. The same machine then always gives the same state.
static inline void stateClear(uint8_t* state, size_t at, size_t size, const struct StateHole* holes, int count) {
	size_t place = at;
	for (int i = 0; i < count && holes[i].at < at; i++) {
		place -= holes[i].size;
	}
	memset(state + place, 0, size);
}

// Into a struct whose holes already hold what they should
static inline void stateKeptLoad(void* console, const uint8_t* state, size_t whole, const struct StateHole* holes,
	int count) {
	size_t from = 0;
	for (int i = 0; i <= count; i++) {
		size_t const to = i < count ? holes[i].at : whole;
		memcpy((uint8_t*) console + from, state, to - from);
		state += to - from;
		from = i < count ? to + holes[i].size : whole;
	}
}

#endif
