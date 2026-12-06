/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "blip.h"

#include <math.h>
#include <string.h>

// kernel[phase][tap]: a unit step that starts phase/BLIP_PHASES of a sample late, as the
// differences from one sample to the next of a windowed sinc's integral. Each phase sums to
// 1 << 15.
static int16_t kernel[BLIP_PHASES + 1][BLIP_TAPS];
static bool kernelMade;

static void makeKernel(void) {
	enum { OVER = 32 };
	const double pi = 3.14159265358979323846;
	for (int phase = 0; phase <= BLIP_PHASES; phase++) {
		double taps[BLIP_TAPS], total = 0;
		for (int tap = 0; tap < BLIP_TAPS; tap++) {
			// The impulse's area over this sample: the sinc at 0.9 of Nyquist under a Blackman
			// window, integrated numerically
			double sum = 0;
			for (int k = 0; k < OVER; k++) {
				double t = tap + (k + 0.5) / OVER - BLIP_TAPS / 2.0 - (double) phase / BLIP_PHASES;
				double x = t * pi * 0.9;
				double sinc = fabs(x) < 1e-9 ? 1 : sin(x) / x;
				double w = (t + BLIP_TAPS / 2.0) / BLIP_TAPS;
				double window = w <= 0 || w >= 1 ? 0 : 0.42 - 0.5 * cos(2 * pi * w) + 0.08 * cos(4 * pi * w);
				sum += sinc * window;
			}
			taps[tap] = sum;
			total += sum;
		}
		int32_t rounded = 0, largest = 0;
		for (int tap = 0; tap < BLIP_TAPS; tap++) {
			kernel[phase][tap] = (int16_t) lrint(taps[tap] / total * 32768);
			rounded += kernel[phase][tap];
			if (kernel[phase][tap] > kernel[phase][largest]) {
				largest = tap;
			}
		}
		// Exactly unit gain, so a step ends at exactly its height
		kernel[phase][largest] += 32768 - rounded;
	}
	kernelMade = true;
}

void blipInit(struct Blip* b, double clockRate, double sampleRate) {
	if (!kernelMade) {
		makeKernel();
	}
	memset(b, 0, sizeof(*b));
	b->factor = (uint64_t) (sampleRate / clockRate * 4294967296.0 + 0.5);
}

void blipDelta(struct Blip* b, int channel, uint32_t clock, int delta) {
	uint64_t at = b->offset + clock * b->factor;
	uint32_t sample = (uint32_t) (at >> 32);
	if (!delta || sample >= BLIP_CAPACITY) {
		return;
	}
	uint32_t fraction = (uint32_t) at;
	int phase = fraction >> (32 - 6);
	int between = (fraction >> (32 - 6 - 8)) & 0xFF;
	const int16_t* k0 = kernel[phase];
	const int16_t* k1 = kernel[phase + 1];
	int32_t* out = &b->buffer[channel][sample];
	for (int tap = 0; tap < BLIP_TAPS; tap++) {
		out[tap] += delta * (k0[tap] + (((k1[tap] - k0[tap]) * between) >> 8));
	}
}

void blipDelta2(struct Blip* b, uint32_t clock, int left, int right) {
	uint64_t at = b->offset + clock * b->factor;
	uint32_t sample = (uint32_t) (at >> 32);
	if ((!left && !right) || sample >= BLIP_CAPACITY) {
		return;
	}
	uint32_t fraction = (uint32_t) at;
	int phase = fraction >> (32 - 6);
	int between = (fraction >> (32 - 6 - 8)) & 0xFF;
	const int16_t* k0 = kernel[phase];
	const int16_t* k1 = kernel[phase + 1];
	int32_t* l = &b->buffer[0][sample];
	int32_t* r = &b->buffer[1][sample];
	for (int tap = 0; tap < BLIP_TAPS; tap++) {
		int32_t weight = k0[tap] + (((k1[tap] - k0[tap]) * between) >> 8);
		l[tap] += left * weight;
		r[tap] += right * weight;
	}
}

void blipEnd(struct Blip* b, uint32_t clocks) {
	// offset counts from the first unread sample
	b->offset += clocks * b->factor;
	b->available = (int) (b->offset >> 32);
	if (b->available > BLIP_CAPACITY) {
		b->available = BLIP_CAPACITY;
	}
}

uint32_t blipClocksFor(const struct Blip* b, int count) {
	uint64_t needed = ((uint64_t) (b->available + count) << 32) - b->offset + b->factor - 1;
	return (uint32_t) (needed / b->factor);
}

int blipRead(struct Blip* b, int16_t* samples, int max) {
	int count = b->available < max ? b->available : max;
	for (int channel = 0; channel < 2; channel++) {
		int32_t sum = b->integrator[channel];
		int32_t* in = b->buffer[channel];
		for (int i = 0; i < count; i++) {
			sum += in[i];
			int32_t s = sum >> 15;
			// A gentle high-pass takes out the chips' DC level
			sum -= s << 6;
			samples[i * 2 + channel] = s < -32768 ? -32768 : s > 32767 ? 32767 : s;
		}
		b->integrator[channel] = sum;
		memmove(in, in + count, (BLIP_CAPACITY + BLIP_TAPS - count) * sizeof(int32_t));
		memset(in + BLIP_CAPACITY + BLIP_TAPS - count, 0, count * sizeof(int32_t));
	}
	b->available -= count;
	b->offset -= (uint64_t) count << 32;
	return count;
}
