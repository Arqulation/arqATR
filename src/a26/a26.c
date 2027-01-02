/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a26.h"
#include "common/state.h"

#include "cpu/jit.h"

#include <ctype.h>
#include <stddef.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The 6507's bus: 13 address lines. A12 picks the cartridge; below it A7 picks the TIA (clear) or
// the RIOT, whose A9 picks RAM (clear) or its ports and timer.

// The TIA runs behind the CPU until something could see it: an access to it, WSYNC, or the end of
// a line (where a frame can end). The DPC's music, which it samples, runs behind it in turn.
static inline void tiaCatchUp(struct A26* a) {
	if (a->tiaOwed) {
		int clocks = a->tiaOwed * 3;
		a->dpcBase = a->accesses - a->tiaOwed;
		a->dpcClockStart = a->tia.frameClock;
		a->tiaOwed = 0;
		tiaClocks(a, clocks);
	}
}

// At a line's end, where the frame can end
static inline void lineCheck(struct A26* a) {
	if (a->tiaOwed * 3 >= TIA_LINE - a->tia.hctr) {
		tiaCatchUp(a);
	}
}

// WSYNC pulls RDY low until the line ends, and the CPU stops at its next read
static inline void hold(struct A26* a) {
	a->wsync = false;
	tiaCatchUp(a);
	a->dpcHold = true;
	uint32_t held = 0;
	if (a->tia.hctr && a->tia.hctr % 3 == 0) {
		held = (uint32_t) (TIA_LINE - a->tia.hctr) / 3;
		riotClocks(&a->riot, held);
		tiaClocks(a, (int) held * 3);
	}
	while (a->tia.hctr) {
		riotClock(&a->riot);
		tiaClocks(a, 3);
		held++;
	}
	// The ARM boards' music clocks count the held cycles too
	if (a->cart.scheme == A26_SCHEME_DPCP) {
		a->cart.dpcpCycles += held;
	} else if (a->cart.scheme == A26_SCHEME_CDF) {
		a->cart.cdfCycles += held;
	}
	a->dpcHold = false;
}

static inline void cycle(struct A26* a) {
	if (a->wsync) {
		hold(a);
	}
	riotClock(&a->riot);
	a->tiaOwed++;
	a->accesses++;
}

// Before the CPU reaches the DPC's music fetchers (5-7) or its level, the TIA and the music are
// where it is. The other fetchers and the random numbers don't go by time.
static inline void dpcSync(struct A26* a, uint16_t address) {
	if (a->cart.scheme == A26_SCHEME_DPC && !(address & 0xF80) && ((address & 7) >= 5 || (address & 0xFFC) == 4)) {
		tiaCatchUp(a);
		a26CartSync(a, a->accesses - 1);
	}
}

static inline uint8_t busRead(struct A26* a, uint16_t address) {
	cycle(a);
	address &= 0x1FFF;
	uint8_t value;
	a->lastWrite = false;
	if (address & 0x1000) {
		bool driven;
		dpcSync(a, address);
		value = a26CartRead(a, address, &driven);
	} else if (!(address & 0x80)) {
		tiaCatchUp(a);
		value = tiaRead(a, address);
	} else if (!(address & 0x200)) {
		value = a->riot.ram[address & 0x7F];
	} else {
		value = riotRead(&a->riot, address);
	}
	a->bus = value;
	a26CartWatch(a, address, value);
	return value;
}

// The right port's clock (pin 4) and data (pin 3) lines after a write to SWCHA or SWACNT: an input
// pin floats high, and the chip can pull the data line low
static void saveKeyPort(struct A26* a) {
	uint8_t lines = a->riot.outA | ~a->riot.ddrA;
	saveKeyLines(&a->key, lines & 8, lines & 4, a->tia.clock / 3 + a->tiaOwed);
	riotInputA(&a->riot, (uint8_t) ((a->riot.inA & 0xF0) | 0x0B | (saveKeyData(&a->key) ? 4 : 0)));
}

static inline void busWrite(struct A26* a, uint16_t address, uint8_t value) {
	// A write waits out WSYNC only if it was strobed by this very instruction's earlier cycle,
	// which no instruction does: RDY stops the CPU on reads
	bool wsync = a->wsync;
	a->wsync = false;
	cycle(a);
	a->wsync = wsync;
	address &= 0x1FFF;
	a->bus = value;
	a->lastWrite = true;
	if (address & 0x1000) {
		dpcSync(a, address);
		a26CartWrite(a, address, value);
	} else if (!(address & 0x80)) {
		tiaCatchUp(a);
		tiaWrite(a, address, value);
	} else if (!(address & 0x200)) {
		a->riot.ram[address & 0x7F] = value;
	} else {
		riotWrite(&a->riot, address, value);
		if (a->saveKey && !(address & 6)) {
			saveKeyPort(a);
		}
	}
	a26CartWatch(a, address, value);
}

#define M6502_BUS struct A26
#define M6502_RD(m, a) busRead(m, a)
#define M6502_WR(m, a, v) busWrite(m, a, v)
#define M6502_NAME(x) a26Cpu##x
#define M6502_CMOS 0
#include "cpu/m6502.inc"

// --- The recompiler's view of the 2600

// The machine caught up with the recompiler's clock: the RIOT's timer and the TIA are owed the cycles
static void jitSync(struct A26* a) {
	uint32_t cycles = (uint32_t) (a->ticks - a->done);
	a->done = a->ticks;
	riotClocks(&a->riot, cycles);
	a->tiaOwed = (uint16_t) (a->tiaOwed + cycles);
	a->accesses += cycles;
}

static void jitMapCode(struct A26* a, unsigned chunk, bool code) {
	a->jitCode[chunk >> 3] = (uint8_t) ((a->jitCode[chunk >> 3] & ~(1 << (chunk & 7))) | code << (chunk & 7));
}

static void jitMapCart(struct A26* a, unsigned chunk, const uint8_t* read, bool rom) {
	jitMapChunk(a->jit, chunk, read, NULL, rom);
	jitMapCode(a, chunk, read && rom);
}

// RAM, and each mapped mirror of the cartridge where its reads are plain
static void jitMapAt(struct A26* a, unsigned chunk) {
	unsigned address = chunk << JIT_CHUNK_SHIFT & 0x1FFF;
	uint8_t* ram = NULL;
	const uint8_t* read = NULL;
	bool rom = false;
	if (!(address & 0x1000)) {
		if ((address & 0x80) && !(address & 0x200) && !a26CartSeesRam(a, (uint16_t) address)) {
			ram = a->riot.ram + (address & 0x7F);
		}
	} else if (a->jitMirrors >> (chunk >> 7) & 1) {
		read = a26CartChunk(a, address & 0x0FFF, &rom);
	}
	jitMapChunk(a->jit, chunk, ram ? ram : read, ram, rom);
	jitMapCode(a, chunk, read && rom);
}

static void jitMapMirror(struct A26* a, unsigned mirror) {
	for (unsigned k = 64; k < 128; k++) {
		jitMapAt(a, mirror * 128 + k);
	}
}

// The cartridge's mirrors mapped again when its banks changed
static void jitCart(struct A26* a) {
	const struct A26Cart* c = &a->cart;
	// Which 1K slices to map again: those that moved, or all four when RAM was switched
	unsigned moved = 0;
	for (int i = 0; i < 4; i++) {
		moved |= (unsigned) (a->jitSlice[i] != c->slice[i]) << i;
	}
	if (a->jitRamOn != c->ramOn || a->jitRamPage != c->ramPage || a->jitControl != c->arControl) {
		moved = 15;
	}
	if (!moved) {
		return;
	}
	memcpy(a->jitSlice, c->slice, sizeof(c->slice));
	a->jitRamOn = c->ramOn;
	a->jitRamPage = c->ramPage;
	a->jitControl = c->arControl;
	// Each mirror shows the same
	for (unsigned k = 64; k < 128; k++) {
		if (moved >> ((k - 64) >> 4) & 1) {
			bool rom = false;
			const uint8_t* read = a26CartChunk(a, (uint16_t) ((k << JIT_CHUNK_SHIFT) & 0x0FFF), &rom);
			for (unsigned mirror = 0; mirror < 8; mirror++) {
				if (a->jitMirrors >> mirror & 1) {
					jitMapCart(a, mirror * 128 + k, read, rom);
				}
			}
		}
	}
}

void a26JitWrote(struct A26* a, uint16_t at, const uint8_t* host) {
	for (unsigned mirror = 0; mirror < 8; mirror++) {
		if (a->jitMirrors >> mirror & 1) {
			// The byte may be in either half
			jitForget(a->jit, (uint16_t) (mirror * 0x2000 + 0x1000 + (at & 0x7FF)), host);
			jitForget(a->jit, (uint16_t) (mirror * 0x2000 + 0x1800 + (at & 0x7FF)), host);
		}
	}
}

// One instruction on the interpreter, in Balanced and Fast
static void jitStep(struct A26* a) {
	a->jitSlow++;
	jitSync(a);
	a26CpuStep(a, &a->cpu);
	lineCheck(a);
	jitCart(a);
}

static void jitStepAt(void* console) {
	jitStep(console);
}

static uint8_t jitRead(void* console, uint16_t address) {
	struct A26* a = console;
	jitSync(a);
	uint8_t value = busRead(a, address);
	a->done = ++a->ticks;
	jitCart(a);
	return value;
}

static void jitWrite(void* console, uint16_t address, uint8_t value) {
	struct A26* a = console;
	jitSync(a);
	busWrite(a, address, value);
	a->done = ++a->ticks;
	if (a->wsync) {
		// The next access is the next instruction's fetch, a read: the hold is now, unless the frame
		// ends first at the instruction's end. The interpreter runs the next instruction before a
		// frame the hold ends is over.
		lineCheck(a);
		if (!a->frameDone) {
			hold(a);
			a->jitOneMore = a->frameDone;
		}
	}
	jitCart(a);
}

// The TIA catches up at each line's end; WSYNC's hold and the frame's end leave compiled code
static uint64_t jitDue(void* console, bool* leave) {
	struct A26* a = console;
	jitSync(a);
	lineCheck(a);
	*leave = a->frameDone || a->wsync || a26CartWaits(a);
	return a->ticks + (uint64_t) ((TIA_LINE - a->tia.hctr + 2) / 3 - a->tiaOwed);
}

static void jitMapAll(struct A26* a) {
	const struct A26Cart* c = &a->cart;
	memcpy(a->jitSlice, c->slice, sizeof(c->slice));
	a->jitRamOn = c->ramOn;
	a->jitRamPage = c->ramPage;
	a->jitControl = c->arControl;
	for (unsigned chunk = 0; chunk < JIT_CHUNKS; chunk++) {
		jitMapAt(a, chunk);
	}
}

static void jitStart(struct A26* a) {
	if (!a26CartJitOk(a)) {
		return;
	}
	struct JitConsole io = {
		.console = a,
		.cpu = &a->cpu,
		.ticks = &a->ticks,
		.cmos = 0,
		.accessTicks = 1,
		.open = &a->jitOpen,
		.bus = &a->bus,
		.step = jitStepAt,
		.due = jitDue,
		.read = jitRead,
		.write = jitWrite,
	};
	a->done = a->ticks;
	a->jitMirrors = 0;
	a->jit = jitCreate(&io);
	if (a->jit) {
		jitMapAll(a);
	}
}

static const uint32_t emulatorPalettes[2][2][128] = {
#include "palettes.inc"
};

// The TIA's colours: 16 hues of the colour subcarrier's phase at 8 brightnesses. PAL's hues
// alternate sides of the colour wheel, and its first and last two are grey.
static void makePalette(struct A26* a) {
	const double pi = 3.14159265358979323846;
	for (int i = 0; i < 256; i++) {
		int hue = i >> 4, luma = i >> 1 & 7;
		double y = 0.05 + luma * 0.92 / 7, saturation = 0.30, angle = 0;
		bool grey = hue == 0;
		if (a->palColors) {
			grey = hue < 2 || hue > 13;
			int step = (hue - 2) >> 1;
			angle = hue & 1 ? (200 + step * 30) : (170 - step * 30);
			angle = angle * pi / 180;
		} else {
			// Hue 1 is gold; each step is 25.7 degrees on, through red, purple, blue and green
			angle = (-44 + (hue - 1) * 25.7) * pi / 180;
		}
		double r, g, b;
		if (grey) {
			r = g = b = luma * 1.0 / 7;
		} else if (a->palColors) {
			double u = saturation * cos(angle), v = saturation * sin(angle);
			r = y + 1.140 * v;
			g = y - 0.395 * u - 0.581 * v;
			b = y + 2.032 * u;
		} else {
			double in = saturation * cos(angle), q = saturation * sin(angle);
			r = y + 0.956 * in + 0.621 * q;
			g = y - 0.272 * in - 0.647 * q;
			b = y - 1.106 * in + 1.703 * q;
		}
		double rgb[3] = { r, g, b };
		uint32_t pixel = 0;
		for (int c = 0; c < 3; c++) {
			double v = rgb[c] < 0 ? 0 : rgb[c] > 1 ? 1 : rgb[c];
			pixel = pixel << 8 | (uint32_t) (v * 255 + 0.5);
		}
		a->palette[i] = pixel;
		a->shown[i] = a->colourSet ? emulatorPalettes[a->colourSet - 1][a->palColors][i >> 1] : pixel;
	}
}

static void setRegion(struct A26* a, bool pal) {
	a->pal = pal;
	// The picture: from a few lines above where games start drawing to where they stop
	a->firstLine = pal ? 43 : 31;
	a->height = pal ? 250 : 210;
	makePalette(a);
	memset(a->rowKept, 0, sizeof(a->rowKept));
}

static void updateInput(struct A26* a) {
	for (int i = 0; i < 2; i++) {
		if (a->controller[i] == A26_DRIVING) {
			int port = a->swapPorts ? i ^ 1 : i;
			uint32_t b = a->input.port[port].buttons;
			// The stick turns the wheel too: a quarter of a code step per frame each way
			a->wheel[i] += a->input.port[port].x / 4096 + (b & A26_RIGHT ? 1 : 0) - (b & A26_LEFT ? 1 : 0);
		}
	}
	uint8_t swcha = 0xFF;
	for (int i = 0; i < 2; i++) {
		int port = a->swapPorts ? i ^ 1 : i;
		uint32_t b = a->input.port[port].buttons;
		uint8_t pins = 0x0F;
		switch (a->controller[i]) {
		case A26_PADDLES:
			// The two paddles' buttons are on the right and left pins
			if (a->swapPaddles) {
				pins = 0x0F & ~((b & A26_FIRE ? 4 : 0) | (b & A26_FIRE_B ? 8 : 0));
			} else {
				pins = 0x0F & ~((b & A26_FIRE ? 8 : 0) | (b & A26_FIRE_B ? 4 : 0));
			}
			break;
		case A26_KEYPAD:
			break;
		case A26_DRIVING: {
			// The wheel turns a two-bit Gray code on the up and down pins
			static const uint8_t gray[4] = { 0, 1, 3, 2 };
			pins = 0x0C | gray[(a->wheel[i] >> 2) & 3];
			break;
		}
		default:
			pins = 0x0F & ~((b & A26_UP ? 1 : 0) | (b & A26_DOWN ? 2 : 0) | (b & A26_LEFT ? 4 : 0)
				| (b & A26_RIGHT ? 8 : 0));
			break;
		}
		if (i && a->saveKey) {
			pins = 0x0B | (saveKeyData(&a->key) ? 4 : 0);
		}
		swcha = i ? (swcha & 0xF0) | pins : (swcha & 0x0F) | pins << 4;
	}
	riotInputA(&a->riot, swcha);
	uint32_t c = a->input.console ^ a->knownSwitches;
	// Reset and Select pull low while held; colour is 1; the difficulty switches are 1 for A (pro)
	a->riot.inB = 0x34 | (c & A26_RESET ? 0 : 1) | (c & A26_SELECT ? 0 : 2) | (c & A26_BW ? 0 : 8)
		| (c & A26_LEFT_PRO ? 0x40 : 0) | (c & A26_RIGHT_PRO ? 0x80 : 0);
}

static void power(struct A26* a) {
	memset(&a->cpu, 0, sizeof(a->cpu));
	memset(a->riot.ram, 0, sizeof(a->riot.ram));
	riotReset(&a->riot);
	a->riot.inA = 0xFF;
	a->riot.inB = 0x3F;
	tiaReset(a);
	a26CartReset(a);
	a->dpcApplied = a->accesses;
	a->bus = 0;
	a->wsync = false;
	a->cpu.s = 0xFD;
	a->cpu.p = FLAG_I | FLAG_U;
	if (!a26CartStart(a)) {
		a26CpuReset(a, &a->cpu);
	}
}

static bool nameHas(const char* name, const char* word) {
	if (!name) {
		return false;
	}
	size_t n = strlen(word);
	for (const char* p = name; *p; p++) {
		size_t i = 0;
		while (i < n && p[i] && tolower((unsigned char) p[i]) == word[i]) {
			i++;
		}
		if (i == n) {
			return true;
		}
	}
	return false;
}

// The first frames tell a PAL game from an NTSC one by their length
static void detectRegion(struct A26* a) {
	if (a->detect && a->lastLines > 200) {
		a->detect--;
		a->detectPal += a->lastLines > 287 ? 1 : -1;
		if (!a->detect) {
			bool pal = a->detectPal > 0;
			if (pal != a->pal) {
				a->palColors |= pal;
				setRegion(a, pal);
			}
		}
	}
}

static struct A26* make(const struct AtrGame* game, char* error, size_t errorSize) {
	struct A26* a = calloc(1, sizeof(*a));
	if (!a) {
		return NULL;
	}
	a->romCopy = malloc(game->size);
	memcpy(a->romCopy, game->data, game->size);
	if (!a26CartLoad(a, a->romCopy, game->size, game->name, error, errorSize)) {
		free(a->romCopy);
		free(a);
		return NULL;
	}
	blipInit(&a->blip, 3579545.0, ATR_SAMPLE_RATE);
	// A PAL game is known by its name until its frames say so; its colours stay PAL even at 60 Hz
	bool pal = game->region == ATR_REGION_PAL || (game->region == ATR_REGION_AUTO
		&& (nameHas(game->name, "(europe") || nameHas(game->name, "(pal") || nameHas(game->name, "(france")
			|| nameHas(game->name, "(germany") || nameHas(game->name, "(australia") || nameHas(game->name, "(spain")
			|| nameHas(game->name, "(italy") || nameHas(game->name, "(uk")));
	a->palColors = pal || a->knownPal;
	a->detect = game->region == ATR_REGION_AUTO ? 40 : 0;
	const char* colours = game->option ? game->option("a26_palette") : NULL;
	a->colourSet = !colours ? 0 : !strcmp(colours, "stella") ? 1 : !strcmp(colours, "z26") ? 2 : 0;
	const char* left = game->option ? game->option("a26_left") : NULL;
	const char* right = game->option ? game->option("a26_right") : NULL;
	const char* kinds[] = { "joystick", "paddles", "keypad", "driving", "genesis" };
	for (int k = 0; k < 5; k++) {
		if (left && !strcmp(left, kinds[k])) {
			a->controller[0] = (enum A26Controller) k;
		}
		if (right && !strcmp(right, kinds[k])) {
			a->controller[1] = (enum A26Controller) k;
		}
	}
	a->wanted[0] = a->controller[0];
	a->wanted[1] = a->controller[1];
	setRegion(a, pal);
	// The chip's 5 ms write
	saveKeyInit(&a->key, pal ? 5911 : 5966);
	for (int p = 0; p < 4; p++) {
		a->input.port[p].gunX = a->input.port[p].gunY = -1;
	}
	updateInput(a);
	power(a);
	return a;
}

static void destroy(void* console) {
	struct A26* a = console;
	if (getenv("ATR_DEBUG")) {
		static const char* const kinds[] = { "joystick", "paddles", "keypad", "driving", "genesis" };
		fprintf(stderr, "ports %s/%s, ", kinds[a->controller[0]], a->saveKey ? "savekey" : kinds[a->controller[1]]);
		fprintf(stderr, "board %s, %d lines, %s%s\n", a26CartName(a), a->lastLines, a->pal ? "PAL" : "NTSC",
			a->cpu.jammed ? ", CPU jammed" : "");
	}
	jitDestroy(a->jit);
	free(a->romCopy);
	free(a);
}

static void reset(void* console, bool hard) {
	struct A26* a = console;
	// The 2600 has no reset line a player can reach: its Reset switch is the game's to read. Only
	// the power switch restarts it.
	if (hard) {
		power(a);
	}
}

static void run(void* console, const struct AtrInput* input) {
	struct A26* a = console;
	a->input = *input;
	updateInput(a);
	a->frameDone = false;
	// A frame is VSYNC to VSYNC; a game that never syncs is cut off after a screenful
	int guard = 0;
	static int trace = -1;
	if (trace < 0) {
		trace = getenv("ATR_TRACE") ? atoi(getenv("ATR_TRACE")) : 0;
	}
	if (atrMode == ATR_EXACT || trace) {
		jitDestroy(a->jit);
		a->jit = NULL;
	} else if (!a->jit) {
		jitStart(a);
	} else if (!a->jitRest) {
		jitCart(a);
	}
	while (!a->frameDone && guard++ < 200000) {
		if (trace > 0) {
			trace--;
			fprintf(stderr, "%04X a%02X x%02X y%02X s%02X p%02X line %d h%d\n", a->cpu.pc, a->cpu.a, a->cpu.x,
				a->cpu.y, a->cpu.s, a->cpu.p, a->tia.line, a->tia.hctr);
		}
		if (a->jit && !a->jitRest && !a->cpu.jammed) {
			// Code in a mirror of the cartridge not mapped yet maps it
			unsigned mirror = a->cpu.pc >> 13, chunk = a->cpu.pc >> JIT_CHUNK_SHIFT;
			if ((a->cpu.pc & 0x1000) && !(a->jitMirrors >> mirror & 1)) {
				a->jitMirrors |= (uint8_t) (1 << mirror);
				jitMapMirror(a, mirror);
				continue;
			}
			if (!(a->jitCode[chunk >> 3] >> (chunk & 7) & 1)) {
				// Nothing compiled can run from here: the interpreter as in Exact
				jitSync(a);
				a->jitSlow++;
				a26CpuStep(a, &a->cpu);
				lineCheck(a);
				a->jitStale = true;
				continue;
			}
			if (a->jitStale) {
				a->jitStale = false;
				jitCart(a);
			}
			if (!a->wsync && !a26CartWaits(a) && jitRun(a->jit)) {
				continue;
			}
			jitStep(a);
			continue;
		}
		a26CpuStep(a, &a->cpu);
		lineCheck(a);
	}
	if (a->jitOneMore) {
		a->jitOneMore = false;
		jitStep(a);
	}
	if (a->jit) {
		jitSync(a);
		if (a->jitRest) {
			a->jitRest--;
		} else if (a->jitSlow > 2500) {
			a->jitRest = 60;
		}
		a->jitSlow = 0;
	}
	tiaCatchUp(a);
	int lines = a->lastLines;
	detectRegion(a);
	for (int y = 0; y < a->height; y++) {
		int line = y + a->firstLine;
		uint32_t* out = a->pixels + (size_t) y * TIA_WIDTH;
		if (line >= lines || line >= A26_MAX_LINES) {
			memset(out, 0, TIA_WIDTH * sizeof(uint32_t));
			a->rowKept[y] = false;
			continue;
		}
		const uint8_t* in = a->lines[line];
		if (a->rowKept[y] && !memcmp(in, a->rowColours[y], TIA_WIDTH)) {
			continue;
		}
		memcpy(a->rowColours[y], in, TIA_WIDTH);
		a->rowKept[y] = true;
		for (int x = 0; x < TIA_WIDTH; x++) {
			out[x] = a->shown[in[x]];
		}
	}
	blipEnd(&a->blip, a->tia.frameClock);
	a->tia.frameClock = 0;
	a->frames++;
}

// A frontend takes the frame rate as the game loads, and not all of them follow a later change, so
// the game's first frames are run on a console of their own until most of the 40 that count agree.
// The game then starts afresh on a console set for its TV; one that can't be told in time is still
// watched as it plays.
static void* create(const struct AtrGame* game, char* error, size_t errorSize) {
	struct A26* a = make(game, error, errorSize);
	if (!a || !a->detect) {
		return a;
	}
	struct A26* probe = make(game, error, errorSize);
	if (!probe) {
		return a;
	}
	for (int f = 0; f < 60 && abs(probe->detectPal) <= probe->detect; f++) {
		probe->frameDone = false;
		for (int guard = 0; !probe->frameDone && guard < 200000; guard++) {
			a26CpuStep(probe, &probe->cpu);
			lineCheck(probe);
		}
		tiaCatchUp(probe);
		blipEnd(&probe->blip, probe->tia.frameClock);
		probe->tia.frameClock = 0;
		detectRegion(probe);
	}
	if (abs(probe->detectPal) > probe->detect) {
		bool pal = probe->detectPal > 0;
		a->detect = 0;
		if (pal != a->pal) {
			a->palColors |= pal;
			setRegion(a, pal);
			a->key.writeCycles = pal ? 5911 : 5966;
		}
	}
	free(probe->romCopy);
	free(probe);
	return a;
}

static void video(void* console, struct AtrVideo* v) {
	struct A26* a = console;
	v->pixels = a->pixels;
	v->width = TIA_WIDTH;
	v->height = a->height;
	v->pitch = TIA_WIDTH;
	v->aspect = 4.0 / 3.0;
}

static int audio(void* console, int16_t* samples, int max) {
	struct A26* a = console;
	return blipRead(&a->blip, samples, max);
}

static double fps(void* console) {
	struct A26* a = console;
	int lines = a->lastLines > 200 ? a->lastLines : a->pal ? 312 : 262;
	return (a->pal ? 3546894.0 : 3579545.0) / TIA_LINE / lines;
}

// The machine as it stands, up to what isn't saved
enum { STATE_WHOLE = offsetof(struct A26, rowKept), STATE_HOLES = 7 };

// What a state leaves out of that, in the order of the struct: memory the board doesn't have, the
// lines (the next frame draws each one it shows), the colours (made from the region) and the empty
// part of the sound's buffer
static int stateHoles(const struct A26* a, struct StateHole holes[STATE_HOLES]) {
	int count = a26CartStateHoles(&a->cart, offsetof(struct A26, cart), holes);
	if (!a->saveKey) {
		holes[count].at = offsetof(struct A26, key.data);
		holes[count++].size = sizeof(a->key.data);
	}
	holes[count].at = offsetof(struct A26, lines);
	holes[count++].size = sizeof(a->lines);
	holes[count].at = offsetof(struct A26, palette);
	holes[count++].size = sizeof(a->palette);
	blipStateHoles(offsetof(struct A26, blip), holes + count);
	return count + 2;
}

static size_t stateSize(void* console) {
	struct StateHole holes[STATE_HOLES];
	int const count = stateHoles(console, holes);
	return stateKeptSize(STATE_WHOLE, holes, count);
}

static bool stateSave(void* console, uint8_t* data) {
	struct A26* a = console;
	tiaCatchUp(a);
	a26CartSync(a, a->accesses);
	struct StateHole holes[STATE_HOLES];
	int const count = stateHoles(a, holes);
	stateKeptSave(data, a, STATE_WHOLE, holes, count);
	stateClear(data, offsetof(struct A26, cart.rom), sizeof(a->cart.rom), holes, count);
	stateClear(data, offsetof(struct A26, romCopy), sizeof(a->romCopy), holes, count);
	return true;
}

// A state brought into the range this console can be in, or false if it is for another game
static bool loaded(struct A26* s, const struct A26* a) {
	if (!a26CartLoaded(&s->cart, &a->cart)) {
		return false;
	}
	s->romCopy = a->romCopy;
	s->saveKey = a->saveKey;
	m6502Loaded(&s->cpu);
	riotLoaded(&s->riot);
	tiaLoaded(&s->tia);
	saveKeyLoaded(&s->key, a->key.writeCycles);
	blipLoaded(&s->blip, a->blip.factor);
	for (int i = 0; i < 2; i++) {
		STATE_BELOW(s->controller[i], A26_GENESIS + 1);
		STATE_BELOW(s->wanted[i], A26_GENESIS + 1);
		STATE_WITHIN(s->wheel[i], -(1 << 30), 1 << 30);
	}
	STATE_WITHIN(s->firstLine, 0, A26_MAX_LINES - 1);
	STATE_WITHIN(s->height, 0, A26_MAX_LINES - s->firstLine);
	STATE_WITHIN(s->detect, 0, 40);
	STATE_WITHIN(s->detectPal, -40, 40);
	bool* const flags[] = { &s->lastWrite, &s->wsync, &s->swapPorts, &s->swapPaddles, &s->knownPal, &s->pal,
		&s->palColors, &s->frameDone };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		STATE_BOOL(*flags[i]);
	}
	return true;
}

static bool stateLoad(void* console, const uint8_t* data, size_t size) {
	struct A26* a = console;
	struct StateHole holes[STATE_HOLES];
	int const count = stateHoles(a, holes);
	// 1.3 and earlier saved the whole of it
	bool const whole = size == STATE_WHOLE;
	if (!whole && size != stateKeptSize(STATE_WHOLE, holes, count)) {
		return false;
	}
	struct A26* s = malloc(sizeof(*s));
	if (!s) {
		return false;
	}
	if (whole) {
		memcpy(s, data, STATE_WHOLE);
	} else {
		// The holes keep what this console has: unused memory, and buffers with nothing in them
		memcpy(s, a, STATE_WHOLE);
		stateKeptLoad(s, data, STATE_WHOLE, holes, count);
	}
	bool ok = loaded(s, a);
	bool const recolor = ok && s->palColors != a->palColors;
	if (ok) {
		memcpy(a, s, STATE_WHOLE);
	}
	free(s);
	if (!ok) {
		return false;
	}
	if (recolor) {
		makePalette(a);
	}
	a->tiaOwed = 0;
	a->dpcApplied = a->accesses;
	memset(a->rowKept, 0, sizeof(a->rowKept));
	if (a->jit) {
		// Code is compiled only from ROM: the banks the state shows are mapped again, and blocks
		// from those it doesn't are kept aside
		a->done = a->ticks;
		jitMapAll(a);
	}
	return true;
}

static uint8_t* memory(void* console, enum AtrMemory which, size_t* size) {
	struct A26* a = console;
	if (which == ATR_MEMORY_SAVE && a->saveKey) {
		*size = sizeof(a->key.data);
		return a->key.data;
	}
	if (which != ATR_MEMORY_RAM) {
		return NULL;
	}
	*size = sizeof(a->riot.ram);
	return a->riot.ram;
}

static enum AtrDevice device(void* console, int port) {
	const struct A26* a = console;
	static const enum AtrDevice devices[] = { ATR_JOYSTICK, ATR_PADDLES, ATR_KEYPAD, ATR_DRIVING, ATR_GENESIS };
	if (port > 1) {
		return ATR_JOYSTICK;
	}
	return devices[a->controller[a->swapPorts ? port ^ 1 : port]];
}

static void plug(void* console, int port, int device) {
	struct A26* a = console;
	if (port < 0 || port > 1) {
		return;
	}
	int jack = a->swapPorts ? port ^ 1 : port;
	static const enum A26Controller kinds[] = { A26_JOYSTICK, A26_PADDLES, A26_KEYPAD, A26_DRIVING, A26_GENESIS };
	a->controller[jack] = device >= 0 && device <= ATR_GENESIS ? kinds[device] : a->wanted[jack];
	updateInput(a);
}

const struct AtrCore a26Core = {
	.system = ATR_2600, .name = "Atari 2600", .create = create, .destroy = destroy, .reset = reset, .run = run,
	.video = video, .audio = audio, .fps = fps, .stateSize = stateSize, .stateSave = stateSave,
	.stateLoad = stateLoad, .memory = memory, .device = device, .plug = plug,
};
