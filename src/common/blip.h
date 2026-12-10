/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_BLIP_H
#define ARQ_ATR_BLIP_H

#include <stdbool.h>
#include <stdint.h>

// Band-limited resampling of a sound chip's output: the chip reports each change of its level at
// the clock it happens, and the changes are laid down as windowed-sinc steps at the host's rate,
// so nothing above the host's Nyquist frequency folds back. Two channels, for the Lynx's stereo.

enum { BLIP_TAPS = 16, BLIP_PHASES = 64, BLIP_CAPACITY = 8192 };

struct Blip {
	// Host samples per chip clock, 32.32 fixed point, and the fraction carried between frames
	uint64_t factor, offset;
	// The step still to be integrated at each coming sample
	int32_t buffer[2][BLIP_CAPACITY + BLIP_TAPS];
	// The running level, and the high-pass filter's memory
	int32_t integrator[2];
	int available;
};

void blipInit(struct Blip* b, double clockRate, double sampleRate);
// A buffer from a save state: the rate is the console's, and one whose samples no sound could have
// left is cleared
void blipLoaded(struct Blip* b, uint64_t factor);
// A change of delta in the chip's output on a channel (0 left, 1 right), clocks into this frame
void blipDelta(struct Blip* b, int channel, uint32_t clock, int delta);
// Changes on both channels at once
void blipDelta2(struct Blip* b, uint32_t clock, int left, int right);
// Ends a frame clocks long: the samples within it can be read
void blipEnd(struct Blip* b, uint32_t clocks);
// How many clocks until count more samples are ready
uint32_t blipClocksFor(const struct Blip* b, int count);
// Takes up to max stereo frames
int blipRead(struct Blip* b, int16_t* samples, int max);

#endif
