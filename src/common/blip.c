/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "blip.h"
#include "state.h"

#include <math.h>
#include <string.h>

// kernel[phase][tap]: a unit step that starts phase/BLIP_PHASES of a sample late, as the
// differences from one sample to the next of a windowed sinc's integral. Each phase sums to
// 1 << 15.
static int16_t kernel[BLIP_PHASES + 1][BLIP_TAPS];
static bool kernelMade;
// Whether a tap's change from one phase to the next always fits 16 bits (it does, by far): what
// the 16-bit multiplies below need
static bool kernelNarrow;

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
	kernelNarrow = true;
	for (int phase = 0; phase < BLIP_PHASES; phase++) {
		for (int tap = 0; tap < BLIP_TAPS; tap++) {
			int change = kernel[phase + 1][tap] - kernel[phase][tap];
			kernelNarrow &= change >= -32768 && change <= 32767;
		}
	}
	kernelMade = true;
}

// A step's taps into both channels: each tap is k0's, moved between/256 of the way to k1's, times
// the step's height. On x86-64 SSE2's 16-bit multiply-adds do it, for heights that fit 16 bits,
// with the plain loop's sums exactly. (AVX2 measured no faster over 16 taps, and on AArch64 the
// compiler's own NEON code for the plain loop beat hand-written NEON.)
static void tapsPlain(int32_t* l, int32_t* r, const int16_t* k0, const int16_t* k1, int between, int left, int right) {
	for (int tap = 0; tap < BLIP_TAPS; tap++) {
		int32_t weight = k0[tap] + (((k1[tap] - k0[tap]) * between) >> 8);
		l[tap] += left * weight;
		r[tap] += right * weight;
	}
}

static inline bool narrow(int left, int right) {
	return kernelNarrow && left >= -32768 && left <= 32767 && right >= -32768 && right <= 32767;
}

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>

// Four taps a time. A multiply-add of 16-bit pairs gives (k1 - k0) * between + k0 * 256, which is
// the weight after the shift; another, with the height beside a zero, gives weight * height.
static void tapsSse2(int32_t* l, int32_t* r, const int16_t* k0, const int16_t* k1, int between, int left, int right) {
	__m128i mul = _mm_set1_epi32(256 << 16 | between);
	__m128i lv = _mm_set1_epi32(left & 0xFFFF), rv = _mm_set1_epi32(right & 0xFFFF);
	for (int tap = 0; tap < BLIP_TAPS; tap += 8) {
		__m128i a = _mm_loadu_si128((const __m128i*) (k0 + tap));
		__m128i d = _mm_sub_epi16(_mm_loadu_si128((const __m128i*) (k1 + tap)), a);
		__m128i weight[2] = {
			_mm_srai_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(d, a), mul), 8),
			_mm_srai_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(d, a), mul), 8),
		};
		for (int half = 0; half < 2; half++) {
			__m128i* lp = (__m128i*) (l + tap + half * 4);
			__m128i* rp = (__m128i*) (r + tap + half * 4);
			_mm_storeu_si128(lp, _mm_add_epi32(_mm_loadu_si128(lp), _mm_madd_epi16(weight[half], lv)));
			_mm_storeu_si128(rp, _mm_add_epi32(_mm_loadu_si128(rp), _mm_madd_epi16(weight[half], rv)));
		}
	}
}

static inline void taps(int32_t* l, int32_t* r, const int16_t* k0, const int16_t* k1, int between, int left, int right) {
	if (narrow(left, right)) {
		tapsSse2(l, r, k0, k1, between, left, right);
	} else {
		tapsPlain(l, r, k0, k1, between, left, right);
	}
}

#else

static inline void taps(int32_t* l, int32_t* r, const int16_t* k0, const int16_t* k1, int between, int left, int right) {
	tapsPlain(l, r, k0, k1, between, left, right);
}

#endif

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
	taps(&b->buffer[0][sample], &b->buffer[1][sample], kernel[phase], kernel[phase + 1], between, left, right);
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
			sum -= s * 64;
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

void blipLoaded(struct Blip* b, uint64_t factor) {
	b->factor = factor;
	// Past the buffer's end there is nothing to read, and the frames to come add to this
	if (b->offset >> 32 > BLIP_CAPACITY) {
		b->offset = (uint64_t) BLIP_CAPACITY << 32 | (uint32_t) b->offset;
	}
	int const ready = b->offset >> 32 < BLIP_CAPACITY ? (int) (b->offset >> 32) : BLIP_CAPACITY;
	STATE_WITHIN(b->available, 0, ready);
	// The samples a sound leaves add up, as blipRead and the taps add them, within 32 bits; a buffer
	// that wouldn't is no sound's, and goes
	bool fits = true;
	for (int channel = 0; channel < 2 && fits; channel++) {
		int64_t sum = b->integrator[channel];
		for (int i = 0; i < BLIP_CAPACITY + BLIP_TAPS && fits; i++) {
			int32_t const v = b->buffer[channel][i];
			sum += v;
			sum -= (sum >> 15) * 64;
			fits = v > -(1 << 30) && v < 1 << 30 && sum > INT32_MIN && sum < INT32_MAX;
		}
	}
	if (!fits) {
		memset(b->buffer, 0, sizeof(b->buffer));
		memset(b->integrator, 0, sizeof(b->integrator));
	}
}
