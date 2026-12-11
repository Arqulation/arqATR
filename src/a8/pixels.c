/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a8.h"

// A stretch of a line with no player or missile on it (a8FillClocks): each colour clock's register
// (PF0-PF3 or BK, never a player's, so 1 to 8) through its colour, two pixels a clock. AVX2 on
// x86-64 (checked at run time unless the build targets it), NEON on ARM, else the plain loop, which
// they match exactly.

static void fillPlain(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count) {
	for (int c = 0; c < count; c++) {
		out[c * 2] = out[c * 2 + 1] = pixel[reg[c]];
	}
}

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>

#define AVX2 __attribute__((target("avx2")))

static bool hasAvx2(void) {
#ifdef __AVX2__
	return true;
#else
	static int known;
	if (!known) {
		__builtin_cpu_init();
		known = __builtin_cpu_supports("avx2") ? 1 : -1;
	}
	return known > 0;
#endif
}

// Eight clocks a time: their registers less one, each twice, pick from the eight colours
AVX2 static void fillAvx2(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count) {
	__m256i colours = _mm256_loadu_si256((const __m256i*) (pixel + 1));
	__m128i one = _mm_set1_epi8(1);
	int c = 0;
	for (; c + 8 <= count; c += 8) {
		__m128i r = _mm_sub_epi8(_mm_loadl_epi64((const __m128i*) &reg[c]), one);
		__m128i twice = _mm_unpacklo_epi8(r, r);
		_mm256_storeu_si256((__m256i*) &out[c * 2], _mm256_permutevar8x32_epi32(colours, _mm256_cvtepu8_epi32(twice)));
		_mm256_storeu_si256((__m256i*) &out[c * 2 + 8],
			_mm256_permutevar8x32_epi32(colours, _mm256_cvtepu8_epi32(_mm_srli_si128(twice, 8))));
	}
	fillPlain(out + c * 2, reg + c, pixel, count - c);
}

void a8FillClocks(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count) {
	if (hasAvx2()) {
		fillAvx2(out, reg, pixel, count);
	} else {
		fillPlain(out, reg, pixel, count);
	}
}

#elif defined(__aarch64__)
#include <arm_neon.h>

// Eight clocks a time, two a store: each clock's register less one, times 4, plus 0 to 3 twice over,
// picks its colour's bytes from colours 1-4 or, 16 lower, from 5-8 (a pick out of a table's range
// is 0)
static inline uint8x16_t pick(uint8x16_t low, uint8x16_t top, uint8x16_t picks, uint8x16_t lane, uint8x16_t high) {
	return vorrq_u8(vqtbl1q_u8(low, vaddq_u8(picks, lane)), vqtbl1q_u8(top, vaddq_u8(picks, high)));
}

void a8FillClocks(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count) {
	static const uint8_t spread[4][16] = {
		{ 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1 },
		{ 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3 },
		{ 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5 },
		{ 6, 6, 6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7 },
	};
	static const uint8_t lanes[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3 };
	uint8x16_t const lane = vld1q_u8(lanes), high = vsubq_u8(lane, vdupq_n_u8(16));
	uint8x16_t const which0 = vld1q_u8(spread[0]), which1 = vld1q_u8(spread[1]);
	uint8x16_t const which2 = vld1q_u8(spread[2]), which3 = vld1q_u8(spread[3]);
	const uint8_t* bytes = (const uint8_t*) (pixel + 1);
	uint8x16_t const low = vld1q_u8(bytes), top = vld1q_u8(bytes + 16);
	int c = 0;
	for (; c + 8 <= count; c += 8) {
		uint8x16_t at = vcombine_u8(vshl_n_u8(vsub_u8(vld1_u8(&reg[c]), vdup_n_u8(1)), 2), vdup_n_u8(0));
		uint8_t* o = (uint8_t*) &out[c * 2];
		vst1q_u8(o, pick(low, top, vqtbl1q_u8(at, which0), lane, high));
		vst1q_u8(o + 16, pick(low, top, vqtbl1q_u8(at, which1), lane, high));
		vst1q_u8(o + 32, pick(low, top, vqtbl1q_u8(at, which2), lane, high));
		vst1q_u8(o + 48, pick(low, top, vqtbl1q_u8(at, which3), lane, high));
	}
	fillPlain(out + c * 2, reg + c, pixel, count - c);
}

#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>

// Eight clocks a time, two a store: each clock's register less one, times 4, plus 0 to 3 twice over,
// picks its colour's bytes from the eight colours
void a8FillClocks(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count) {
	static const uint8_t spread[4][16] = {
		{ 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1 },
		{ 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3 },
		{ 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5 },
		{ 6, 6, 6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7 },
	};
	static const uint8_t lanes[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3 };
	uint8x16_t const lane = vld1q_u8(lanes);
	const uint8_t* bytes = (const uint8_t*) (pixel + 1);
	uint8x8x4_t colours = { { vld1_u8(bytes), vld1_u8(bytes + 8), vld1_u8(bytes + 16), vld1_u8(bytes + 24) } };
	int c = 0;
	for (; c + 8 <= count; c += 8) {
		uint8x8_t at = vshl_n_u8(vsub_u8(vld1_u8(&reg[c]), vdup_n_u8(1)), 2);
		for (int k = 0; k < 4; k++) {
			uint8x16_t which = vld1q_u8(spread[k]);
			uint8x16_t picks = vaddq_u8(vcombine_u8(vtbl1_u8(at, vget_low_u8(which)), vtbl1_u8(at, vget_high_u8(which))), lane);
			uint8x16_t got = vcombine_u8(vtbl4_u8(colours, vget_low_u8(picks)), vtbl4_u8(colours, vget_high_u8(picks)));
			vst1q_u8((uint8_t*) &out[c * 2 + k * 4], got);
		}
	}
	fillPlain(out + c * 2, reg + c, pixel, count - c);
}

#else

void a8FillClocks(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count) {
	fillPlain(out, reg, pixel, count);
}

#endif
