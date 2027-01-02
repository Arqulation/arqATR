/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a26.h"
#include "common/state.h"
#include "md5.h"
#include "common/thumb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 2600 cartridges: the console gives them 4K at $1000, and anything larger has a board that
// switches banks, mostly when certain addresses ("hotspots") are touched. Games come as bare ROM
// images, so the board is told from the size and from the code that drives it.

enum {
	B_2K, B_4K, B_F8, B_F6, B_F4, B_FA, B_FA2, B_E0, B_E7, B_FE, B_3F, B_3E, B_UA, B_0840, B_CV, B_F0, B_EF, B_DF,
	B_BF, B_DPC, B_AR, B_32IN1, B_SB, B_X07, B_DPCP, B_CDF, B_COUNT
};
_Static_assert((int) B_DPC == (int) A26_SCHEME_DPC, "the DPC's scheme number");
_Static_assert((int) B_DPCP == (int) A26_SCHEME_DPCP, "DPC+'s scheme number");
_Static_assert((int) B_CDF == (int) A26_SCHEME_CDF, "CDF's scheme number");

static const char* const names[B_COUNT] = {
	"2K", "4K", "F8", "F6", "F4", "FA", "FA2", "E0", "E7", "FE", "3F", "3E", "UA", "0840", "CV", "F0", "EF", "DF",
	"BF", "DPC", "AR", "32-in-1", "SB", "X07", "DPC+", "CDF"
};

const char* a26CartName(const struct A26* a) {
	return names[a->cart.scheme];
}

// How many times a byte sequence appears
static int count(const uint8_t* rom, size_t size, const uint8_t* pattern, size_t length) {
	int found = 0;
	for (size_t i = 0; i + length <= size; i++) {
		if (!memcmp(rom + i, pattern, length)) {
			found++;
			i += length - 1;
		}
	}
	return found;
}

#define HAS(rom, size, ...) (count(rom, size, (const uint8_t[]) { __VA_ARGS__ }, sizeof((const uint8_t[]) { __VA_ARGS__ })))

// A Superchip's 128 bytes of RAM sit over the first 256 bytes of every bank (a write port and a
// read port), and a dump of that area reads the RAM twice: its two halves are the same
static bool hasSuperchip(const uint8_t* rom, size_t size) {
	for (size_t bank = 0; bank + 256 <= size; bank += 4096) {
		if (memcmp(rom + bank, rom + bank + 128, 128)) {
			return false;
		}
	}
	return true;
}

static bool isE0(const uint8_t* rom, size_t size) {
	return HAS(rom, size, 0x8D, 0xE0, 0x1F) || HAS(rom, size, 0x8D, 0xE0, 0x5F) || HAS(rom, size, 0x8D, 0xE9, 0xFF)
		|| HAS(rom, size, 0x0C, 0xE0, 0x1F) || HAS(rom, size, 0xAD, 0xE0, 0x1F) || HAS(rom, size, 0xAD, 0xE9, 0xFF)
		|| HAS(rom, size, 0xAD, 0xED, 0xFF) || HAS(rom, size, 0xAD, 0xF3, 0xBF);
}

static bool isE7(const uint8_t* rom, size_t size) {
	return HAS(rom, size, 0xAD, 0xE2, 0xFF) || HAS(rom, size, 0xAD, 0xE5, 0xFF) || HAS(rom, size, 0xAD, 0xE5, 0x1F)
		|| HAS(rom, size, 0xAD, 0xE7, 0x1F) || HAS(rom, size, 0x0C, 0xE7, 0x1F) || HAS(rom, size, 0x8D, 0xE7, 0xFF)
		|| HAS(rom, size, 0x8D, 0xE7, 0x1F);
}

static bool isFE(const uint8_t* rom, size_t size) {
	// The JSRs of the few games on this board, and no F8 hotspot written
	if (HAS(rom, size, 0x8D, 0xF9, 0x1F) >= 2 || HAS(rom, size, 0x8D, 0xF9, 0xFF) >= 2) {
		return false;
	}
	return HAS(rom, size, 0x20, 0x00, 0xD0, 0xC6, 0xC5) || HAS(rom, size, 0x20, 0xC3, 0xF8, 0xA5, 0x82)
		|| HAS(rom, size, 0xD0, 0xFB, 0x20, 0x73, 0xFE) || HAS(rom, size, 0xD0, 0xFB, 0x20, 0x68, 0xFE)
		|| HAS(rom, size, 0x20, 0x00, 0xF0, 0x84, 0xD6);
}

static bool isUA(const uint8_t* rom, size_t size) {
	return HAS(rom, size, 0x8D, 0x40, 0x02) || HAS(rom, size, 0xAD, 0x40, 0x02) || HAS(rom, size, 0xBD, 0x1F, 0x02)
		|| HAS(rom, size, 0x2C, 0xC0, 0x02) || HAS(rom, size, 0x8D, 0xC0, 0x02) || HAS(rom, size, 0xAD, 0xC0, 0x02)
		|| HAS(rom, size, 0x2C, 0xB0, 0x0F) >= 2;
}

static bool is0840(const uint8_t* rom, size_t size) {
	// Its two hotspots are each touched at least twice
	return HAS(rom, size, 0xAD, 0x00, 0x08) >= 2 || HAS(rom, size, 0xAD, 0x40, 0x08) >= 2
		|| HAS(rom, size, 0x2C, 0x00, 0x08) >= 2 || HAS(rom, size, 0x0C, 0x00, 0x08, 0x4C) >= 2
		|| HAS(rom, size, 0x0C, 0xFF, 0x0F, 0x4C) >= 2;
}

static bool isCV(const uint8_t* rom, size_t size) {
	return HAS(rom, size, 0x9D, 0xFF, 0xF3) || HAS(rom, size, 0x99, 0x00, 0xF4);
}

static bool isEF(const uint8_t* rom, size_t size) {
	return HAS(rom, size, 0x0C, 0xE0, 0xFF) || HAS(rom, size, 0xAD, 0xE0, 0xFF) || HAS(rom, size, 0x0C, 0xE0, 0x1F)
		|| HAS(rom, size, 0xAD, 0xE0, 0x1F);
}

static bool isSB(const uint8_t* rom, size_t size) {
	return HAS(rom, size, 0xBD, 0x00, 0x08) || HAS(rom, size, 0xAD, 0x00, 0x08);
}

static int detect(const uint8_t* rom, size_t size) {
	// CDF's ARM driver names itself three times, CDFJ+'s once
	if ((size == 32768 || size == 65536 || size == 131072 || size == 262144 || size == 524288)
		&& (HAS(rom, size, 'C', 'D', 'F') >= 3 || HAS(rom, size, 'P', 'L', 'U', 'S', 'C', 'D', 'F', 'J'))) {
		return B_CDF;
	}
	// DPC+'s ARM driver names itself twice in its first 3K
	if (size == 32768 && HAS(rom, 3072, 'D', 'P', 'C', '+') >= 2) {
		return B_DPCP;
	}
	if (size % 8448 == 0 || size == 6144) {
		return B_AR;
	}
	if (size == 8195) {
		// An 8K image with three bytes of a dumper's on the end
		return B_F8;
	}
	if (size == 10240 || size == 10495) {
		return B_DPC;
	}
	if (size <= 2048 || (size == 4096 && !memcmp(rom, rom + 2048, 2048))) {
		return isCV(rom, size) ? B_CV : B_2K;
	}
	if (size <= 4096) {
		return isCV(rom, size) ? B_CV : B_4K;
	}
	if (size <= 8192) {
		if (hasSuperchip(rom, size)) {
			return B_F8;
		}
		if (size == 8192 && !memcmp(rom, rom + 4096, 4096)) {
			return B_4K;
		}
		if (isE0(rom, size)) {
			return B_E0;
		}
		if (HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00)) {
			return B_3E;
		}
		if (HAS(rom, size, 0x85, 0x3F) >= 2) {
			return B_3F;
		}
		if (isUA(rom, size)) {
			return B_UA;
		}
		if (isFE(rom, size)) {
			return B_FE;
		}
		if (is0840(rom, size)) {
			return B_0840;
		}
		if (HAS(rom, size, 0xAD, 0xE4, 0xFF) || HAS(rom, size, 0xAD, 0xE5, 0xFF) || HAS(rom, size, 0xAD, 0xE6, 0xFF)) {
			return B_E7;
		}
		return B_F8;
	}
	if (size == 12288) {
		return isE7(rom, size) ? B_E7 : B_FA;
	}
	if (size <= 16384) {
		if (hasSuperchip(rom, size)) {
			return B_F6;
		}
		if (isE7(rom, size)) {
			return B_E7;
		}
		if (HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00)) {
			return B_3E;
		}
		if (HAS(rom, size, 0x85, 0x3F) >= 2) {
			return B_3F;
		}
		return B_F6;
	}
	if (size == 24576 || size == 28672) {
		return B_FA2;
	}
	if (size <= 32768) {
		if (hasSuperchip(rom, size)) {
			return B_F4;
		}
		if (HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00)) {
			return B_3E;
		}
		if (HAS(rom, size, 0x85, 0x3F) >= 2) {
			return B_3F;
		}
		return B_F4;
	}
	if (size == 65536) {
		if (HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00)) {
			return B_3E;
		}
		if (HAS(rom, size, 0x85, 0x3F) >= 2) {
			return B_3F;
		}
		if (isEF(rom, size)) {
			return B_EF;
		}
		// 32 games of 2K behind a counter that moves on at each power-on
		const uint8_t* vector = rom + 2048 - 4;
		bool multi = true;
		for (int game = 0; game < 32 && multi; game++) {
			multi = (vector[game * 2048 + 1] & 0xF0) == 0xF0;
		}
		return multi && !HAS(rom, size, 0x8D, 0xF0, 0xFF) && !HAS(rom, size, 0xAD, 0xF0, 0xFF) ? B_32IN1 : B_F0;
	}
	if (size == 131072) {
		if (HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00)) {
			return B_3E;
		}
		if (HAS(rom, size, 0x85, 0x3F) >= 2) {
			return B_3F;
		}
		return isSB(rom, size) ? B_SB : B_DF;
	}
	if (size == 262144) {
		if (HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00)) {
			return B_3E;
		}
		if (HAS(rom, size, 0x85, 0x3F) >= 2) {
			return B_3F;
		}
		return isSB(rom, size) ? B_SB : B_BF;
	}
	return HAS(rom, size, 0x85, 0x3E, 0xA9, 0x00) ? B_3E : B_3F;
}

static void setBank(struct A26Cart* c, unsigned bank) {
	unsigned banks = c->size / 4096;
	c->bank = banks ? bank % banks : 0;
	for (int i = 0; i < 4; i++) {
		c->slice[i] = c->bank * 4096 + i * 1024;
	}
}

// --- CDF (CDF, CDFJ and CDFJ+): data streams, fast jumps and three music voices kept in the
// Harmony's RAM by its ARM driver, after Stella's CartCDF

enum { CDF0, CDF1, CDFJ, CDFJ_PLUS };
enum { CDF_DISPLAY = 32768 - 2048, CDF_COMM = 0x20, CDF_JUMPS = 0x21 };

static uint32_t word(const uint8_t* p) {
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
}

static void setWord(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}

// Which driver it is, by the names in its first 2K, and where that one keeps its streams
static void cdfSetup(struct A26Cart* c) {
	const uint8_t* rom = c->rom;
	for (uint32_t i = 0; i < 2048; i += 4) {
		if (word(rom + i) == 0x53554C50 && word(rom + i + 4) == 0x4A464443 && word(rom + i + 8) == 1) {
			c->cdfKind = CDFJ_PLUS;
			break;
		}
	}
	if (c->cdfKind == CDFJ_PLUS) {
		for (uint32_t i = 0; i < 2048; i += 4) {
			uint32_t v = word(rom + i);
			c->cdfLdx |= v == 0x135200A2;
			c->cdfLdy |= v == 0x135200A0;
			if ((v & 0xFFFFFF00) == 0xE2422000) {
				c->cdfFetcherOffset = (uint16_t) i;
			}
		}
	} else {
		uint8_t version = 0;
		for (uint32_t i = 0; i < 2048; i += 4) {
			if (!memcmp(rom + i, "CDF", 3) && !memcmp(rom + i + 4, "CDF", 3) && !memcmp(rom + i + 8, "CDF", 3)) {
				version = rom[i + 3];
				break;
			}
		}
		c->cdfKind = version == 0x4A ? CDFJ : version ? CDF1 : CDF0;
	}
	switch (c->cdfKind) {
	case CDF0:
		c->cdfAmplitude = 0x22;
		c->cdfJumpMask = 0xFF;
		c->cdfStreams = 0x6E0;
		c->cdfIncrements = 0x768;
		c->cdfWaves = 0x7F0;
		break;
	case CDF1:
		c->cdfAmplitude = 0x22;
		c->cdfJumpMask = 0xFF;
		c->cdfStreams = 0xA0;
		c->cdfIncrements = 0x128;
		c->cdfWaves = 0x1B0;
		break;
	default:
		c->cdfAmplitude = 0x23;
		c->cdfJumpMask = 0xFE;
		c->cdfStreams = 0x98;
		c->cdfIncrements = 0x124;
		c->cdfWaves = 0x1B0;
	}
}

// Seven 4K banks after the driver (and, but for CDFJ+, 2K of the game's ARM code)
static void cdfBank(struct A26Cart* c, unsigned bank) {
	uint32_t base = c->cdfKind == CDFJ_PLUS ? 2048 : 4096;
	c->bank = bank % 7;
	for (int i = 0; i < 4; i++) {
		c->slice[i] = base + c->bank * 4096 + i * 1024;
	}
}

static void cdfReset(struct A26Cart* c) {
	memcpy(c->harmonyRam, c->rom, 2048);
	memset(c->harmonyRam + 2048, 0, CDF_DISPLAY);
	cdfBank(c, c->cdfKind == CDFJ_PLUS ? 0 : 6);
	c->cdfMode = 0xFF;
	c->cdfJumps = c->cdfJumpStream = 0;
	c->cdfJumpOperand = 0;
	c->cdfFetchOperand = 0xFFFF;
	memset(c->cdfMusic, 0, sizeof(c->cdfMusic));
	memset(c->cdfNote, 0, sizeof(c->cdfNote));
	memset(c->cdfWaveSize, 27, sizeof(c->cdfWaveSize));
	c->cdfAudioAt = c->cdfCycles;
	c->cdfOsc = 0;
}

// A stream's next byte from the display data, its pointer moved on by its increment
static uint8_t cdfStream(struct A26Cart* c, unsigned stream, uint32_t increment) {
	uint8_t* pointerAt = c->harmonyRam + c->cdfStreams + stream * 4;
	uint32_t pointer = word(pointerAt);
	uint8_t v;
	if (c->cdfKind == CDFJ_PLUS) {
		uint32_t i = pointer >> 16;
		v = i < CDF_DISPLAY ? c->harmonyRam[2048 + i] : 0;
		pointer += increment << 8;
	} else {
		v = c->harmonyRam[2048 + (pointer >> 20)];
		pointer += increment << 12;
	}
	setWord(pointerAt, pointer);
	return v;
}

// The music voices step at the board's 20 kHz, counted from the 6507's cycles (three times the
// clock rate, to keep it whole)
static void cdfMusicCatchUp(struct A26* a) {
	struct A26Cart* c = &a->cart;
	uint64_t rate = a->pal ? 3546894 : 3579575;
	uint64_t osc = (uint64_t) (c->cdfCycles - c->cdfAudioAt) * 60000 + c->cdfOsc;
	uint32_t clocks = (uint32_t) (osc / rate);
	c->cdfOsc = (uint32_t) (osc % rate);
	c->cdfAudioAt = c->cdfCycles;
	for (int i = 0; i < 3; i++) {
		c->cdfMusic[i] += c->cdfNote[i] * clocks;
	}
}

static uint8_t cdfAmplitude(struct A26* a) {
	struct A26Cart* c = &a->cart;
	bool plus = c->cdfKind == CDFJ_PLUS;
	cdfMusicCatchUp(a);
	if (!(c->cdfMode & 0xF0)) {
		// Digital: a 4-bit sample, two to the byte, from ROM or RAM
		uint32_t at = word(c->harmonyRam + c->cdfWaves) + (c->cdfMusic[0] >> (plus ? 13 : 21));
		uint8_t v = 0;
		if (at < c->size) {
			v = c->rom[at];
		} else if (at >= 0x40000000 && at < 0x40008000) {
			v = c->harmonyRam[at - 0x40000000];
		}
		if (!(c->cdfMusic[0] & 1u << (plus ? 12 : 20))) {
			v >>= 4;
		}
		return v & 0x0F;
	}
	// The three voices' waveforms summed at their positions
	uint8_t v = 0;
	for (int i = 0; i < 3; i++) {
		uint32_t wave = word(c->harmonyRam + c->cdfWaves + i * 4) - (0x40000000 + 2048);
		if (!plus && wave >= 4096) {
			wave &= 4095;
		} else if (plus && wave >= CDF_DISPLAY) {
			wave = 0;
		}
		unsigned shift = c->cdfWaveSize[i] < 31 ? c->cdfWaveSize[i] : 31;
		v += c->harmonyRam[2048 + ((uint64_t) wave + (c->cdfMusic[i] >> shift)) % CDF_DISPLAY];
	}
	return v;
}

// The driver's ARM routines the game's code calls through: set a voice's note, restart its wave,
// read where it is, and set its wave's size
static bool cdfArmRoutine(struct Thumb* t, uint32_t from) {
	struct A26Cart* c = t->board;
	uint32_t first = c->cdfKind == CDF0 ? 0x6E2 : 0x752;
	if (from < first || from > first + 12 || (from - first) & 3) {
		return false;
	}
	uint32_t voice = t->r[2];
	switch ((from - first) / 4) {
	case 0:
		if (voice < 3) {
			c->cdfNote[voice] = t->r[3];
		}
		break;
	case 1:
		if (voice < 3) {
			c->cdfMusic[voice] = 0;
		}
		break;
	case 2:
		t->r[2] = voice < 3 ? c->cdfMusic[voice] : 0;
		break;
	default:
		if (voice < 3) {
			c->cdfWaveSize[voice] = (uint8_t) t->r[3];
		}
	}
	return true;
}

// The driver's RAM, but for the streams' pointers and increments it shares with the game's code
static bool cdfGuarded(const struct Thumb* t, uint32_t offset) {
	const struct A26Cart* c = t->board;
	if (offset <= 0x28 || offset >= 0x800) {
		return false;
	}
	switch (c->cdfKind) {
	case CDF0:
		return offset < 0x6E0;
	case CDF1:
		return offset < 0xA0 || offset >= 0xA0 + 284;
	case CDFJ:
		return offset < 0x98 || offset >= 0x98 + 292;
	default:
		return (offset < 0x98 || offset >= 0x98 + 292) && offset != 0x3E0;
	}
}

// The Harmony's RAM as the board's ARM sees it
static uint32_t cdfRamSize(const struct A26Cart* c) {
	return c->size >= 262144 ? 32768 : c->size >= 65536 ? 16384 : 8192;
}

// The game's C: CDF's at $808 with its stack at the top of 8K, CDFJ+'s where its header says
static void cdfCall(struct A26Cart* c) {
	struct Thumb t = {
		.rom = c->rom, .romSize = c->size, .ram = c->harmonyRam,
		.ramSize = cdfRamSize(c),
		.armRoutine = cdfArmRoutine, .guarded = cdfGuarded, .board = c
	};
	uint32_t start = 0x808, lr = 0x800, sp = 0x40001FFC;
	if (c->cdfKind == CDFJ_PLUS) {
		start = lr = word(c->rom + 0x17F8) & ~1u;
		sp = word(c->rom + 0x17F4);
	}
	if (!thumbCall(&t, start, lr, sp, 20000000) && getenv("ATR_DEBUG")) {
		fprintf(stderr, "CDF ARM: %s at %08X\n", t.fault ? t.fault : "?", t.faultAddress);
	}
}

static uint8_t cdfRead(struct A26* a, uint16_t at) {
	struct A26Cart* c = &a->cart;
	uint32_t offset = c->slice[at >> 10] + (at & 0x3FF);
	uint8_t byte = c->rom[offset];
	// The two operand bytes of a fast jump come from a stream
	if (c->cdfJumps && c->cdfJumpOperand == at) {
		c->cdfJumps--;
		c->cdfJumpOperand++;
		return cdfStream(c, c->cdfJumpStream, 0x100);
	}
	bool fast = !(c->cdfMode & 0x0F);
	uint8_t next = offset + 1 < c->size ? c->rom[offset + 1] : 0;
	uint8_t after = offset + 2 < c->size ? c->rom[offset + 2] : 0;
	if (fast && byte == 0x4C && !(next & c->cdfJumpMask) && !after) {
		c->cdfJumps = 2;
		c->cdfJumpOperand = at + 1;
		c->cdfJumpStream = (uint8_t) (next + CDF_JUMPS);
		return byte;
	}
	c->cdfJumpOperand = 0;
	// Fast fetch: the operand of an LDA # (or LDX #, LDY #) just read that names a stream is
	// that stream's next byte
	if (fast && c->cdfFetchOperand == at && c->cdfCycles == c->cdfFetchArmed + 1) {
		unsigned first = c->cdfFetcherOffset ? c->harmonyRam[c->cdfFetcherOffset] : 0;
		if (byte >= first && byte <= first + c->cdfAmplitude) {
			c->cdfFetchOperand = 0xFFFF;
			unsigned stream = byte - first;
			if (stream == c->cdfAmplitude) {
				return cdfAmplitude(a);
			}
			return cdfStream(c, stream, (uint16_t) word(c->harmonyRam + c->cdfIncrements + stream * 4));
		}
	}
	c->cdfFetchOperand = 0xFFFF;
	if (at >= 0xFF4 && at <= 0xFFB) {
		cdfBank(c, c->cdfKind == CDFJ_PLUS ? at - 0xFF4 : at - 0xFF5 + 7);
	}
	if (fast && (byte == 0xA9 || (c->cdfLdx && byte == 0xA2) || (c->cdfLdy && byte == 0xA0))) {
		c->cdfFetchOperand = at + 1;
		c->cdfFetchArmed = c->cdfCycles;
	}
	return byte;
}

static void cdfWrite(struct A26Cart* c, uint16_t at, uint8_t value) {
	uint8_t* comm = c->harmonyRam + c->cdfStreams + CDF_COMM * 4;
	uint32_t pointer = word(comm);
	switch (at) {
	case 0xFF0:
		// Into the display data through the communication stream
		if (c->cdfKind == CDFJ_PLUS) {
			if (pointer >> 16 < CDF_DISPLAY) {
				c->harmonyRam[2048 + (pointer >> 16)] = value;
			}
			pointer += 0x10000;
		} else {
			c->harmonyRam[2048 + (pointer >> 20)] = value;
			pointer += 0x100000;
		}
		setWord(comm, pointer);
		break;
	case 0xFF1:
		// Its pointer, a byte at a time
		pointer <<= 8;
		pointer = c->cdfKind == CDFJ_PLUS ? (pointer & 0xFF000000) | (uint32_t) value << 16
			: (pointer & 0xF0000000) | (uint32_t) value << 20;
		setWord(comm, pointer);
		break;
	case 0xFF2:
		c->cdfMode = value;
		break;
	case 0xFF3:
		if (value >= 254) {
			cdfCall(c);
		}
		break;
	default:
		if (at >= 0xFF4 && at <= 0xFFB) {
			cdfBank(c, c->cdfKind == CDFJ_PLUS ? at - 0xFF4 : at - 0xFF5 + 7);
		}
	}
}

void a26CartReset(struct A26* a) {
	struct A26Cart* c = &a->cart;
	uint32_t last = c->size >= 4096 ? c->size - 4096 : 0;
	c->feArmed = false;
	c->ramOn = false;
	c->ramPage = 0;
	switch (c->scheme) {
	case B_2K:
	case B_CV:
		for (int i = 0; i < 4; i++) {
			c->slice[i] = (i & 1) * 1024 % c->size;
		}
		break;
	case B_E0:
		// Three switchable 1K slices and the last 1K fixed
		c->slice[0] = 4 * 1024;
		c->slice[1] = 5 * 1024;
		c->slice[2] = 6 * 1024;
		c->slice[3] = 7 * 1024;
		break;
	case B_E7:
	case B_3F:
	case B_3E:
		c->slice[0] = 0;
		c->slice[1] = 1024;
		c->slice[2] = c->size - 2048;
		c->slice[3] = c->size - 1024;
		c->bank = 0;
		break;
	case B_32IN1:
		// The next game at each power-on; a reset keeps it
		for (int i = 0; i < 4; i++) {
			c->slice[i] = c->bank % 32 * 2048 + (i & 1) * 1024;
		}
		break;
	default: {
		// Where a board's latch wakes up is chance, and games are built to start from any bank;
		// these are the banks the references start in
		unsigned bank = 0;
		switch (c->scheme) {
		case B_F8:
		case B_DPC:
		case B_BF:
		case B_EF:
			bank = 1;
			break;
		case B_FA:
			bank = 2;
			break;
		case B_F0:
		case B_DF:
			bank = 15;
			break;
		case B_SB:
			bank = last / 4096;
			break;
		}
		setBank(c, c->startBank ? c->startBank - 1u : bank);
		break;
	}
	}
	if (c->scheme == B_DPCP) {
		// Six 4K banks after the 3K driver, starting in the last. The display data and frequency
		// table that follow them are copied into RAM, where the game changes them.
		for (int i = 0; i < 4; i++) {
			c->slice[i] = 3072 + 5 * 4096 + i * 1024;
		}
		c->bank = 5;
		memset(c->harmonyRam, 0, sizeof(c->harmonyRam));
		memcpy(c->harmonyRam + 3072, c->rom + 3072 + 24576, 5120);
		memset(c->dpcpFrac, 0, sizeof(c->dpcpFrac));
		memset(c->dpcpFracInc, 0, sizeof(c->dpcpFracInc));
		memset(c->dpcpMusic, 0, sizeof(c->dpcpMusic));
		memset(c->dpcpNote, 0, sizeof(c->dpcpNote));
		memset(c->dpcpWave, 0, sizeof(c->dpcpWave));
		c->dpcpRandom = 0x2B435044;
		c->dpcpParamCount = 0;
		c->dpcpFastFetch = c->dpcpLdaImmediate = false;
		c->dpcpCycles = c->dpcpOsc = 0;
	}
	if (c->scheme == B_CDF) {
		cdfReset(c);
	}
	c->dpcRandom = 1;
	c->dpcClock = 0;
	memset(c->dpcTop, 0, sizeof(c->dpcTop));
	memset(c->dpcBottom, 0, sizeof(c->dpcBottom));
	memset(c->dpcFlag, 0, sizeof(c->dpcFlag));
	memset(c->dpcCounter, 0, sizeof(c->dpcCounter));
	memset(c->dpcMusic, 0, sizeof(c->dpcMusic));
}

// The hotspots of the boards that switch on an access to the cartridge's own addresses
static void hotspot(struct A26Cart* c, uint16_t address) {
	uint16_t a = address & 0x0FFF;
	switch (c->scheme) {
	case B_F8:
		if (a >= 0xFF8 && a <= 0xFF9) {
			setBank(c, a - 0xFF8);
		}
		break;
	case B_F6:
		if (a >= 0xFF6 && a <= 0xFF9) {
			setBank(c, a - 0xFF6);
		}
		break;
	case B_F4:
		if (a >= 0xFF4 && a <= 0xFFB) {
			setBank(c, a - 0xFF4);
		}
		break;
	case B_FA:
		if (a >= 0xFF8 && a <= 0xFFA) {
			setBank(c, a - 0xFF8);
		}
		break;
	case B_FA2:
		if (a >= 0xFF5 && a <= 0xFFB) {
			setBank(c, a - 0xFF5);
		}
		break;
	case B_EF:
		if (a >= 0xFE0 && a <= 0xFEF) {
			setBank(c, a - 0xFE0);
		}
		break;
	case B_DF:
		if (a >= 0xFC0 && a <= 0xFDF) {
			setBank(c, a - 0xFC0);
		}
		break;
	case B_BF:
		if (a >= 0xF80 && a <= 0xFBF) {
			setBank(c, a - 0xF80);
		}
		break;
	case B_F0:
		if (a == 0xFF0) {
			setBank(c, c->bank + 1);
		}
		break;
	case B_E0:
		if (a >= 0xFE0 && a <= 0xFF7) {
			c->slice[(a - 0xFE0) >> 3] = (a & 7) * 1024;
		}
		break;
	case B_E7:
		if (a >= 0xFE0 && a <= 0xFE7) {
			// Seven 2K ROM banks or, as the eighth, 1K of RAM
			// The 8K and 12K boards have the last of the 16K one's banks
			unsigned banks = c->size / 2048;
			unsigned bank = a - 0xFE0;
			c->ramOn = bank == 7;
			bank = bank + banks >= 8 ? bank + banks - 8 : 0;
			c->slice[0] = bank % banks * 2048;
			c->slice[1] = c->slice[0] + 1024;
		} else if (a >= 0xFE8 && a <= 0xFEB) {
			c->ramPage = a - 0xFE8;
		}
		break;
	case B_DPC:
		if (a >= 0xFF8 && a <= 0xFF9) {
			setBank(c, a - 0xFF8);
		}
		break;
	}
}

static uint8_t dpcMusicLevel(const struct A26Cart* c) {
	// The three music fetchers' flags weighted 4, 5 and 6
	static const uint8_t levels[8] = { 0, 4, 5, 9, 6, 10, 11, 15 };
	unsigned i = 0;
	for (int f = 5; f < 8; f++) {
		if (c->dpcMusic[f] && c->dpcFlag[f]) {
			i |= 1 << (f - 5);
		}
	}
	return levels[i];
}

static void dpcFlagUpdate(struct A26Cart* c, int f) {
	uint8_t low = c->dpcCounter[f] & 0xFF;
	if (low == c->dpcTop[f]) {
		c->dpcFlag[f] = 0xFF;
	} else if (low == c->dpcBottom[f]) {
		c->dpcFlag[f] = 0;
	}
}

static uint8_t dpcRead(struct A26Cart* c, uint16_t a) {
	int f = a & 7, function = a >> 3 & 7;
	// Every access clocks the random number generator
	c->dpcRandom = c->dpcRandom << 1
		| (~(c->dpcRandom >> 7 ^ c->dpcRandom >> 5 ^ c->dpcRandom >> 4 ^ c->dpcRandom >> 3) & 1);
	if (a < 0x08) {
		return f < 4 ? c->dpcRandom : dpcMusicLevel(c);
	}
	// The 2K of graphics is read from its end backwards
	uint8_t data = c->rom[c->size >= 10240 ? 8192 + (2047 - (c->dpcCounter[f] & 0x7FF)) : 0];
	uint8_t result = 0;
	switch (function) {
	case 1:
		result = data;
		break;
	case 2:
		result = data & c->dpcFlag[f];
		break;
	case 7:
		result = c->dpcFlag[f];
		break;
	}
	if (!(f >= 5 && c->dpcMusic[f])) {
		c->dpcCounter[f] = (c->dpcCounter[f] - 1) & 0x7FF;
		dpcFlagUpdate(c, f);
	}
	return result;
}

static void dpcWrite(struct A26Cart* c, uint16_t a, uint8_t value) {
	int f = a & 7;
	switch (a >> 3 & 7) {
	case 0:
		c->dpcTop[f] = value;
		c->dpcFlag[f] = 0;
		break;
	case 1:
		c->dpcBottom[f] = value;
		break;
	case 2:
		if (f >= 5 && c->dpcMusic[f]) {
			// A music fetcher's counter restarts from its top
			c->dpcCounter[f] = (c->dpcCounter[f] & 0x700) | c->dpcTop[f];
		} else {
			c->dpcCounter[f] = (c->dpcCounter[f] & 0x700) | value;
		}
		dpcFlagUpdate(c, f);
		break;
	case 3:
		c->dpcCounter[f] = (c->dpcCounter[f] & 0xFF) | (value & 7) << 8;
		if (f >= 5) {
			c->dpcMusic[f] = value & 0x10;
		}
		break;
	case 6:
		c->dpcRandom = 1;
		break;
	}
}

// --- DPC+: data fetchers over 4K of display RAM, after Stella's CartDPCPlus

static void dpcpBank(struct A26Cart* c, unsigned bank) {
	c->bank = bank;
	for (int i = 0; i < 4; i++) {
		c->slice[i] = 3072 + bank * 4096 + i * 1024;
	}
}

// The music voices step at the board's 20 kHz, counted from the 6507's cycles since last time
static void dpcpMusicCatchUp(struct A26Cart* c) {
	uint64_t osc = (uint64_t) c->dpcpCycles * 20000 + c->dpcpOsc;
	uint32_t clocks = (uint32_t) (osc / 1193192);
	c->dpcpOsc = (uint32_t) (osc % 1193192);
	c->dpcpCycles = 0;
	for (int i = 0; i < 3; i++) {
		c->dpcpMusic[i] += c->dpcpNote[i] * clocks;
	}
}

static uint8_t dpcpRead(struct A26Cart* c, uint16_t at) {
	uint8_t* display = c->harmonyRam + 3072;
	int i = at & 7;
	uint8_t flag = (uint8_t) (c->dpcTop[i] - (c->dpcCounter[i] & 0xFF)) > (uint8_t) (c->dpcTop[i] - c->dpcBottom[i])
		? 0xFF : 0;
	uint8_t v = 0;
	switch (at >> 3 & 7) {
	case 0:
		switch (i) {
		case 0:
			// The 32-bit LFSR forward
			c->dpcpRandom = (c->dpcpRandom & 1u << 10 ? 0x10ADAB1Eu : 0) ^ (c->dpcpRandom >> 11 | c->dpcpRandom << 21);
			return (uint8_t) c->dpcpRandom;
		case 1: {
			// And back
			uint32_t r = c->dpcpRandom;
			c->dpcpRandom = r & 1u << 31 ? (0x10ADAB1Eu ^ r) << 11 | (0x10ADAB1Eu ^ r) >> 21 : r << 11 | r >> 21;
			return (uint8_t) c->dpcpRandom;
		}
		case 2:
		case 3:
		case 4:
			return (uint8_t) (c->dpcpRandom >> ((i - 1) * 8));
		case 5:
			// The three voices' waveforms summed at their positions
			dpcpMusicCatchUp(c);
			for (int k = 0; k < 3; k++) {
				v += display[((c->dpcpWave[k] << 5) + (c->dpcpMusic[k] >> 27)) & 0xFFF];
			}
			return v;
		}
		return 0;
	case 1:
		v = display[c->dpcCounter[i]];
		c->dpcCounter[i] = (c->dpcCounter[i] + 1) & 0xFFF;
		return v;
	case 2:
		v = display[c->dpcCounter[i]] & flag;
		c->dpcCounter[i] = (c->dpcCounter[i] + 1) & 0xFFF;
		return v;
	case 3:
		v = display[(c->dpcpFrac[i] >> 8) & 0xFFF];
		c->dpcpFrac[i] = (c->dpcpFrac[i] + c->dpcpFracInc[i]) & 0xFFFFF;
		return v;
	case 4:
		return i < 4 ? flag : 0;
	}
	return 0;
}

// CALLFUNCTION: two copies done by the driver, or the game's own ARM code
static void dpcpCall(struct A26Cart* c, uint8_t function) {
	uint8_t* display = c->harmonyRam + 3072;

	uint16_t from = c->dpcpParam[1] << 8 | c->dpcpParam[0];
	uint16_t to = c->dpcCounter[c->dpcpParam[2] & 7];
	switch (function) {
	case 0:
		c->dpcpParamCount = 0;
		break;
	case 1:
		// From anywhere after the driver, the display data's first copy included
		for (unsigned k = 0; k < c->dpcpParam[3] && from + k < c->size - 3072 && to + k < 4096; k++) {
			display[to + k] = c->rom[3072 + from + k];
		}
		c->dpcpParamCount = 0;
		break;
	case 2:
		for (unsigned k = 0; k < c->dpcpParam[3] && to + k < 4096; k++) {
			display[to + k] = c->dpcpParam[0];
		}
		c->dpcpParamCount = 0;
		break;
	case 254:
	case 255: {
		// The game's C, at $C08 with its stack at the top of RAM, back to the driver at $C00
		struct Thumb t = { .rom = c->rom, .romSize = c->size, .ram = c->harmonyRam, .ramSize = 8192 };
		if (!thumbCall(&t, 0xC08, 0xC00, 0x40001FFC, 2000000) && getenv("ATR_DEBUG")) {
			fprintf(stderr, "DPC+ ARM: %s at %08X\n", t.fault ? t.fault : "?", t.faultAddress);
		}
		break;
	}
	}
}

static void dpcpWrite(struct A26Cart* c, uint16_t at, uint8_t value) {
	uint8_t* display = c->harmonyRam + 3072;

	int i = at & 7;
	switch ((at - 0x28) >> 3 & 15) {
	case 0:
		// The jitter drivers clear the fraction here
		c->dpcpFrac[i] = (c->dpcpFrac[i] & 0x0F00FF) | (uint32_t) value << 8;
		break;
	case 1:
		c->dpcpFrac[i] = (uint32_t) (value & 0x0F) << 16 | (c->dpcpFrac[i] & 0xFFFF);
		break;
	case 2:
		c->dpcpFracInc[i] = value;
		c->dpcpFrac[i] &= 0x0FFF00;
		break;
	case 3:
		c->dpcTop[i] = value;
		break;
	case 4:
		c->dpcBottom[i] = value;
		break;
	case 5:
		c->dpcCounter[i] = (c->dpcCounter[i] & 0xF00) | value;
		break;
	case 6:
		switch (i) {
		case 0:
			c->dpcpFastFetch = !value;
			break;
		case 1:
			if (c->dpcpParamCount < 8) {
				c->dpcpParam[c->dpcpParamCount++] = value;
			}
			break;
		case 2:
			dpcpCall(c, value);
			break;
		case 5:
		case 6:
		case 7:
			c->dpcpWave[i - 5] = value & 0x7F;
			break;
		}
		break;
	case 7:
		c->dpcCounter[i] = (c->dpcCounter[i] - 1) & 0xFFF;
		display[c->dpcCounter[i]] = value;
		break;
	case 8:
		c->dpcCounter[i] = (uint16_t) ((value & 0x0F) << 8) | (c->dpcCounter[i] & 0xFF);
		break;
	case 9:
		switch (i) {
		case 0:
			c->dpcpRandom = 0x2B435044;
			break;
		case 1:
		case 2:
		case 3:
		case 4: {
			int shift = (i - 1) * 8;
			c->dpcpRandom = (c->dpcpRandom & ~(0xFFu << shift)) | (uint32_t) value << shift;
			break;
		}
		default: {
			const uint8_t* f = c->harmonyRam + 7168 + value * 4;
			dpcpMusicCatchUp(c);
			c->dpcpNote[i - 5] = f[0] | f[1] << 8 | f[2] << 16 | (uint32_t) f[3] << 24;
			break;
		}
		}
		break;
	case 10:
		display[c->dpcCounter[i]] = value;
		c->dpcCounter[i] = (c->dpcCounter[i] + 1) & 0xFFF;
		break;
	}
}

// The DPC's music oscillator, about 20 kHz, counts the three music fetchers down
static void dpcClock(struct A26Cart* c) {
	// 1.19 MHz CPU cycles against the oscillator: one step every 59.66 cycles
	c->dpcClock += 20000;
	if (c->dpcClock < 1193182) {
		return;
	}
	c->dpcClock -= 1193182;
	for (int f = 5; f < 8; f++) {
		if (!c->dpcMusic[f]) {
			continue;
		}
		uint8_t low = c->dpcCounter[f] & 0xFF;
		low = low == 0 || low > c->dpcTop[f] ? c->dpcTop[f] : low - 1;
		c->dpcCounter[f] = (c->dpcCounter[f] & 0x700) | low;
		c->dpcFlag[f] = low > c->dpcBottom[f] ? 0 : 0xFF;
		if (c->dpcTop[f] < c->dpcBottom[f]) {
			c->dpcFlag[f] = 0;
		}
	}
}

// --- The Supercharger: 6K of RAM in three 2K banks and a 2K ROM, mapped by a control register. A
// byte is written by reading $F0xx (the low byte is the data) and then touching the address to
// write, five address changes later.

static const uint8_t* arSlice(const struct A26Cart* c, int half) {
	// The control register's bank bits pick what the two 2K halves show; 3 is the ROM
	static const uint8_t layouts[8][2] = { { 2, 3 }, { 0, 3 }, { 2, 0 }, { 0, 2 }, { 2, 3 }, { 1, 3 }, { 2, 1 },
		{ 1, 2 } };
	uint8_t which = layouts[c->arControl >> 2 & 7][half];
	return which == 3 ? c->arRom : c->arRam[which];
}

// Loads one of the tape's loads into RAM, as the Supercharger's ROM does from the audio, and
// leaves the registers the ROM would
static bool arLoad(struct A26* a, uint8_t load) {
	struct A26Cart* c = &a->cart;
	unsigned loads = c->size / 8448;
	const uint8_t* image = NULL;
	for (unsigned i = 0; i < loads; i++) {
		if (c->rom[i * 8448 + 8192 + 5] == load) {
			image = c->rom + i * 8448;
			break;
		}
	}
	if (!image) {
		if (loads != 1) {
			return false;
		}
		image = c->rom;
	}
	const uint8_t* header = image + 8192;
	// A load holds 32 pages, whatever a damaged header counts
	for (int page = 0; page < header[3] && page < 32; page++) {
		int bank = header[16 + page] & 3;
		int at = header[16 + page] >> 2 & 7;
		if (bank < 3) {
			memcpy(c->arRam[bank] + at * 256, image + page * 256, 256);
			for (int k = 0; a->jit && k < 256; k++) {
				a26JitWrote(a, (uint16_t) (at * 256 + k), c->arRam[bank] + at * 256 + k);
			}
		}
	}
	// As the ROM does, the last step runs from RAM: the load's control byte, waiting in the data
	// latch, goes to the control register (which may switch the ROM out), then the game starts
	static const uint8_t leave[4] = { 0xCD, 0xF8, 0xFF, 0x4C };
	memcpy(a->riot.ram + 0x7A, leave, sizeof(leave));
	a->riot.ram[0x7E] = header[0];
	a->riot.ram[0x7F] = header[1];
	// Games read the control byte back from $80 to switch banks themselves
	a->riot.ram[0x00] = header[2];
	c->arData = header[2];
	c->arPending = 0;
	return true;
}

bool a26CartLoad(struct A26* a, const uint8_t* rom, size_t size, const char* name, char* error, size_t errorSize) {
	struct A26Cart* c = &a->cart;
	if (size < 16) {
		snprintf(error, errorSize, "not a 2600 game: too small");
		return false;
	}
	memset(c, 0, sizeof(*c));
	c->rom = rom;
	c->size = (uint32_t) size;
	c->scheme = detect(rom, size);
	// What is known of the game by its MD5: its board, when its code doesn't make it clear, and
	// how it is played
	static const struct {
		uint8_t md5[16];
		uint8_t board, superchip, left, right, swapPorts, swapPaddles, leftPro, rightPro, bw, startBank, palColors;
	} games[] = {
#include "games.inc"
	};
	uint8_t digest[16];
	arqMd5(rom, size, digest);
	bool superchip = false;
	a->controller[0] = a26DetectController(rom, size, 0);
	a->controller[1] = a26DetectController(rom, size, 1);
	a->saveKey = a26DetectSaveKey(rom, size);
	for (size_t i = 0; i < sizeof(games) / sizeof(games[0]); i++) {
		if (memcmp(games[i].md5, digest, 16)) {
			continue;
		}
		if (games[i].board) {
			c->scheme = games[i].board - 1;
			superchip = games[i].superchip;
		}
		if (games[i].left) {
			a->controller[0] = (enum A26Controller) games[i].left;
		}
		if (games[i].right) {
			a->controller[1] = (enum A26Controller) games[i].right;
		}
		c->startBank = games[i].startBank;
		a->knownPal = games[i].palColors;
		a->swapPorts = games[i].swapPorts;
		a->swapPaddles = games[i].swapPaddles;
		a->knownSwitches = (games[i].leftPro ? A26_LEFT_PRO : 0) | (games[i].rightPro ? A26_RIGHT_PRO : 0)
			| (games[i].bw ? A26_BW : 0);
	}
	if (size == 8195) {
		c->size = 8192;
	}
	if (c->scheme == B_4K && size == 8192) {
		c->size = 4096;
	}
	if (c->scheme == B_2K && size == 4096) {
		c->size = 2048;
	}
	c->superchip = superchip || ((c->scheme == B_F8 || c->scheme == B_F6 || c->scheme == B_F4) && hasSuperchip(rom, size));
	if (c->scheme == B_AR) {
		// The Supercharger's own ROM is not needed. In its place: a reset vector to $F850, the
		// entry games call for their next load (its number in $80), where reading the opcode does
		// the whole load (arLoad) and the code then leaves through the few bytes arLoad puts at $FA.
		memset(c->arRom, 0xEA, sizeof(c->arRom));
		static const uint8_t enter[] = { 0xA2, 0xFF, 0x9A, 0xD8, 0x4C, 0xFA, 0x00 };
		memcpy(c->arRom + 0x50, enter, sizeof(enter));
		c->arRom[0x7FC] = 0x50;
		c->arRom[0x7FD] = 0xF8;
	}
	if (c->scheme == B_CDF) {
		cdfSetup(c);
	}
	(void) name;
	return true;
}

// Where in the ROM a cartridge address is, through its slice
static inline uint32_t romOffset(const struct A26Cart* c, uint16_t at) {
	uint32_t offset = c->slice[at >> 10] + (at & 0x3FF);
	return c->size & (c->size - 1) ? offset % c->size : offset & (c->size - 1);
}

static inline uint8_t romAt(const struct A26Cart* c, uint16_t at) {
	return c->rom[romOffset(c, at)];
}

uint8_t a26CartRead(struct A26* a, uint16_t address, bool* driven) {
	struct A26Cart* c = &a->cart;
	uint16_t at = address & 0x0FFF;
	*driven = true;
	if (c->scheme == B_AR) {
		// The write delay counts address changes, this access's included
		if (address != c->arLastAddress) {
			c->arLastAddress = address;
			if (c->arTransitions < 6) {
				c->arTransitions++;
			}
		}
		int half = at >> 11;
		uint8_t* memory = (uint8_t*) arSlice(c, half);
		if (at == 0x850 && memory == c->arRom && !a->lastWrite) {
			arLoad(a, a->riot.ram[0]);
			return c->arRom[0x50];
		}
		if (!(at & 0xF00) && (!c->arWriteEnable || !c->arPending)) {
			// An access to $F0xx puts its low byte in the data latch and arms a write
			c->arData = at & 0xFF;
			c->arPending = 1;
			c->arTransitions = 0;
		} else if (at == 0xFF8) {
			// The control register takes the latch's value
			c->arPending = 0;
			c->arControl = c->arData;
			c->arWriteEnable = c->arControl & 2;
			c->arPower = !(c->arControl & 1);
			memory = (uint8_t*) arSlice(c, half);
		} else if (c->arWriteEnable && c->arPending && c->arTransitions == 5) {
			// The fifth address after the latch is written, if RAM is there
			if (memory != c->arRom) {
				memory[at & 0x7FF] = c->arData;
				if (a->jit) {
					a26JitWrote(a, at, &memory[at & 0x7FF]);
				}
			}
			c->arPending = 0;
		}
		return memory[at & 0x7FF];
	}
	if (c->scheme == B_CDF) {
		return cdfRead(a, at);
	}
	if (c->scheme == B_DPCP) {
		uint8_t byte = romAt(c, at);
		// Fast fetch: the operand of an LDA # that names a register is that register's value
		if (c->dpcpFastFetch && c->dpcpLdaImmediate && byte < 0x28) {
			at = byte;
		}
		c->dpcpLdaImmediate = false;
		if (at < 0x28) {
			return dpcpRead(c, at);
		}
		if (at >= 0xFF6 && at <= 0xFFB) {
			dpcpBank(c, at - 0xFF6);
		}
		c->dpcpLdaImmediate = c->dpcpFastFetch && byte == 0xA9;
		return byte;
	}
	hotspot(c, address);
	if (c->superchip) {
		if (at < 0x80) {
			// Reading the write port writes what is on the bus
			c->ram[at] = a->bus;
			return a->bus;
		}
		if (at < 0x100) {
			return c->ram[at & 0x7F];
		}
	}
	switch (c->scheme) {
	case B_FA:
	case B_FA2:
		if (at < 0x100) {
			c->ram[at] = a->bus;
			return a->bus;
		}
		if (at < 0x200) {
			return c->ram[at & 0xFF];
		}
		break;
	case B_CV:
		if (at < 0x400) {
			return c->ram[at];
		}
		if (at < 0x800) {
			c->ram[at & 0x3FF] = a->bus;
			return a->bus;
		}
		break;
	case B_E7:
		if (c->ramOn && at < 0x400) {
			c->ram[at] = a->bus;
			return a->bus;
		}
		if (c->ramOn && at < 0x800) {
			return c->ram[at & 0x3FF];
		}
		if (at >= 0x800 && at < 0x900) {
			c->ram[1024 + c->ramPage * 256 + (at & 0xFF)] = a->bus;
			return a->bus;
		}
		if (at >= 0x900 && at < 0xA00) {
			return c->ram[1024 + c->ramPage * 256 + (at & 0xFF)];
		}
		break;
	case B_3E:
		if (c->ramOn && at < 0x400) {
			return c->ram[at];
		}
		if (c->ramOn && at < 0x800) {
			c->ram[at & 0x3FF] = a->bus;
			return a->bus;
		}
		break;
	case B_DPC:
		if (at < 0x40) {
			return dpcRead(c, at);
		}
		if (at < 0x80) {
			return a->bus;
		}
		break;
	}
	return romAt(c, at);
}

bool a26CartJitOk(const struct A26* a) {
	return a->cart.scheme != B_DPCP && a->cart.scheme != B_CDF;
}

const uint8_t* a26CartChunk(const struct A26* a, uint16_t at, bool* rom) {
	const struct A26Cart* c = &a->cart;
	*rom = false;
	if (c->scheme == B_AR) {
		// The data latch's page and the control register's chunk are the board's; its ROM is only
		// the load routine
		const uint8_t* memory = arSlice(c, at >> 11);
		if (at < 0x100 || (at & 0xFC0) == 0xFC0 || memory == c->arRom) {
			return NULL;
		}
		*rom = true;
		return memory + (at & 0x7FF);
	}
	// The hotspots: BF's are in the 64 bytes before the last, the others' in the last
	switch (c->scheme) {
	case B_2K:
	case B_4K:
	case B_CV:
	case B_32IN1:
	case B_FE:
	case B_3F:
	case B_3E:
	case B_UA:
	case B_0840:
	case B_SB:
	case B_X07:
		break;
	default:
		if ((at & 0xFC0) == (c->scheme == B_BF ? 0xF80 : 0xFC0)) {
			return NULL;
		}
	}
	if (c->superchip && at < 0x100) {
		return at < 0x80 ? NULL : c->ram + (at & 0x7F);
	}
	switch (c->scheme) {
	case B_FA:
	case B_FA2:
		if (at < 0x200) {
			return at < 0x100 ? NULL : c->ram + (at & 0xFF);
		}
		break;
	case B_CV:
		if (at < 0x800) {
			return at < 0x400 ? c->ram + at : NULL;
		}
		break;
	case B_E7:
		if (c->ramOn && at < 0x800) {
			return at < 0x400 ? NULL : c->ram + (at & 0x3FF);
		}
		if (at >= 0x800 && at < 0xA00) {
			return at < 0x900 ? NULL : c->ram + 1024 + c->ramPage * 256 + (at & 0xFF);
		}
		break;
	case B_3E:
		if (c->ramOn && at < 0x800) {
			return at < 0x400 ? c->ram + at : NULL;
		}
		break;
	case B_DPC:
		if (at < 0x80) {
			return NULL;
		}
		break;
	}
	// An image whose size isn't a multiple of 64 wraps inside its last chunk
	uint32_t offset = romOffset(c, at);
	if (offset + 64 > c->size) {
		return NULL;
	}
	*rom = true;
	return c->rom + offset;
}

bool a26CartSeesRam(const struct A26* a, uint16_t address) {
	switch (a->cart.scheme) {
	case B_FE:
		return (address & 0x1FC0) == 0x01C0;
	case B_0840:
	case B_SB:
	case B_X07:
		return address & 0x0800;
	}
	return false;
}

bool a26CartWaits(const struct A26* a) {
	const struct A26Cart* c = &a->cart;
	return c->feArmed || (c->scheme == B_AR && c->arWriteEnable && c->arPending);
}

void a26CartSync(struct A26* a, uint32_t to) {
	for (; (int32_t) (to - a->dpcApplied) > 0; a->dpcApplied++) {
		dpcClock(&a->cart);
	}
}

void a26CartWrite(struct A26* a, uint16_t address, uint8_t value) {
	struct A26Cart* c = &a->cart;
	uint16_t at = address & 0x0FFF;
	if (c->scheme == B_AR) {
		bool driven;
		a26CartRead(a, address, &driven);
		return;
	}
	if (c->scheme == B_CDF) {
		cdfWrite(c, at, value);
		return;
	}
	if (c->scheme == B_DPCP) {
		if (at >= 0x28 && at < 0x80) {
			dpcpWrite(c, at, value);
		} else if (at >= 0xFF6 && at <= 0xFFB) {
			dpcpBank(c, at - 0xFF6);
		}
		return;
	}
	hotspot(c, address);
	if (c->superchip && at < 0x80) {
		c->ram[at] = value;
		return;
	}
	switch (c->scheme) {
	case B_FA:
	case B_FA2:
		if (at < 0x100) {
			c->ram[at] = value;
		}
		break;
	case B_CV:
		if (at >= 0x400 && at < 0x800) {
			c->ram[at & 0x3FF] = value;
		}
		break;
	case B_E7:
		if (c->ramOn && at < 0x400) {
			c->ram[at] = value;
		} else if (at >= 0x800 && at < 0x900) {
			c->ram[1024 + c->ramPage * 256 + (at & 0xFF)] = value;
		}
		break;
	case B_3E:
		if (c->ramOn && at >= 0x400 && at < 0x800) {
			c->ram[at & 0x3FF] = value;
		}
		break;
	case B_DPC:
		if (at >= 0x40 && at < 0x80) {
			dpcWrite(c, at, value);
		}
		break;
	}
}

void a26CartWatch(struct A26* a, uint16_t address, uint8_t value) {
	struct A26Cart* c = &a->cart;
	switch (c->scheme) {
	case B_FE:
		// The board watches the stack: the byte after an access to $01FE is the high byte of a
		// JSR's or RTS's address, and its bit 5 is the bank
		if (c->feArmed) {
			setBank(c, value & 0x20 ? 0 : 1);
			c->feArmed = false;
		} else if ((address & 0x1FFF) == 0x01FE) {
			c->feArmed = true;
		}
		break;
	case B_3F:
		// A write to the TIA's $00-$3F also latches a 2K bank into the lower half
		if (!(address & 0x1000) && (address & 0x1FFF) <= 0x3F && a->lastWrite) {
			unsigned banks = c->size / 2048;
			c->slice[0] = value % banks * 2048;
			c->slice[1] = c->slice[0] + 1024;
		}
		break;
	case B_3E:
		if (!(address & 0x1000) && a->lastWrite) {
			uint16_t at = address & 0x1FFF;
			if (at == 0x3F) {
				unsigned banks = c->size / 2048;
				c->slice[0] = value % banks * 2048;
				c->slice[1] = c->slice[0] + 1024;
				c->ramOn = false;
			} else if (at == 0x3E) {
				// One 1K RAM bank is all any game image here asks for
				c->ramOn = true;
			}
		}
		break;
	case B_UA:
		if ((address & 0x1FFF) == 0x0220 || (address & 0x1FFF) == 0x0240) {
			setBank(c, (address & 0x40) != 0);
		}
		break;
	case B_0840:
		if ((address & 0x1840) == 0x0800) {
			setBank(c, 0);
		} else if ((address & 0x1840) == 0x0840) {
			setBank(c, 1);
		}
		break;
	case B_SB:
		if ((address & 0x1800) == 0x0800) {
			setBank(c, address & 0x7F);
		}
		break;
	case B_X07:
		if ((address & 0x180F) == 0x080D) {
			setBank(c, (address & 0xF0) >> 4);
		} else if ((address & 0x1880) == 0 && (c->bank & 0xE) == 0xE) {
			setBank(c, ((address & 0x40) >> 6) | 0xE);
		}
		break;
	case B_DPCP:
		c->dpcpCycles++;
		break;
	case B_CDF:
		c->cdfCycles++;
		break;
	case B_AR:
		// Address changes are what the write delay counts (the cartridge's own are counted as
		// they are read)
		if (!(address & 0x1000) && address != c->arLastAddress) {
			c->arLastAddress = address;
			if (c->arTransitions < 6) {
				c->arTransitions++;
			}
		}
		break;
	}
}

bool a26CartStart(struct A26* a) {
	return false;
}

int a26CartSound(struct A26* a, uint32_t frameClock) {
	if (a->cart.scheme != B_DPC) {
		return 0;
	}
	// Each access's three TIA clocks see the oscillator as it was before the access
	a26CartSync(a, a->dpcHold ? a->accesses : a->dpcBase + (frameClock - a->dpcClockStart) / 3);
	return dpcMusicLevel(&a->cart);
}

int a26CartStateHoles(const struct A26Cart* c, size_t at, struct StateHole holes[2]) {
	int count = 0;
	// The Supercharger's RAM and ROM
	if (c->scheme != B_AR) {
		holes[count].at = at + offsetof(struct A26Cart, arRam);
		holes[count++].size = sizeof(c->arRam) + sizeof(c->arRom);
	}
	// The Harmony's RAM, as far as the board has it: CDFJ+ takes the CPU's writes to all of it
	size_t const harmony = c->scheme == B_DPCP ? 8192
		: c->scheme != B_CDF ? 0 : c->cdfKind == CDFJ_PLUS ? sizeof(c->harmonyRam) : cdfRamSize(c);
	if (harmony < sizeof(c->harmonyRam)) {
		holes[count].at = at + offsetof(struct A26Cart, harmonyRam) + harmony;
		holes[count++].size = sizeof(c->harmonyRam) - harmony;
	}
	return count;
}

bool a26CartLoaded(struct A26Cart* c, const struct A26Cart* live) {
	// A state for another game's board is refused; what the board found in the ROM is the game's
	if (c->size != live->size || c->scheme != live->scheme) {
		return false;
	}
	c->rom = live->rom;
	c->cdfKind = live->cdfKind;
	c->cdfStreams = live->cdfStreams;
	c->cdfIncrements = live->cdfIncrements;
	c->cdfWaves = live->cdfWaves;
	c->cdfFetcherOffset = live->cdfFetcherOffset;
	c->startBank = live->startBank;
	for (int i = 0; i < 4; i++) {
		if (c->scheme == B_CDF && c->slice[i] > c->size - 1024) {
			return false;
		}
	}
	c->ramPage &= 3;
	for (int i = 0; i < 8; i++) {
		c->dpcCounter[i] &= 0xFFF;
		c->dpcpFrac[i] &= 0xFFFFF;
		STATE_BOOL(c->dpcMusic[i]);
	}
	for (int i = 0; i < 3; i++) {
		c->dpcpWave[i] &= 0x7F;
	}
	STATE_BELOW(c->dpcpParamCount, 9);
	bool* const flags[] = { &c->superchip, &c->ramOn, &c->feArmed, &c->arWriteEnable, &c->arPower, &c->dpcpFastFetch,
		&c->dpcpLdaImmediate, &c->cdfLdx, &c->cdfLdy };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		STATE_BOOL(*flags[i]);
	}
	return true;
}
