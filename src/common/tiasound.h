/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_TIASOUND_H
#define ARQ_ATR_TIASOUND_H

#include <stdbool.h>
#include <stdint.h>

// The TIA's two sound channels (2600, and the 7800's TIA): a frequency divider, a 5-bit and a
// 4-bit shift register whose feedback AUDC picks, and a 4-bit volume. The chip clocks them in two
// phases, twice a scanline.

struct TiaChannel {
	uint8_t audc, audf, audv;
	uint8_t divider, noise, pulse;
	bool enable, noiseFeedback, noiseBit, hold;
};

struct TiaSound {
	struct TiaChannel channel[2];
};

void tiaSoundReset(struct TiaSound* s);
// The TIA's sound from a save state, brought into range
void tiaSoundLoaded(struct TiaSound* s);
// The two clock phases, both channels
void tiaSoundPhase0(struct TiaSound* s);
void tiaSoundPhase1(struct TiaSound* s);
// The mixed output now, as a signed 16-bit level (0 for silence up to about 20000)
int tiaSoundLevel(const struct TiaSound* s);

#endif
