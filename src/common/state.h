/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_STATE_H
#define ARQ_ATR_STATE_H

#include <stdbool.h>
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

#endif
