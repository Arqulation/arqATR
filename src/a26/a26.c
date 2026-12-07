/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a26.h"

#include <ctype.h>
#include <stddef.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The 6507's bus: 13 address lines. A12 picks the cartridge; below it A7 picks the TIA (clear) or
// the RIOT, whose A9 picks RAM (clear) or its ports and timer.

// The TIA runs behind the CPU until something could see it: an access to it, WSYNC, or the end of
// a line (where a frame can end). The DPC's music, which it samples, keeps it in step.
static inline void tiaCatchUp(struct A26* a) {
	if (a->tiaOwed) {
		int clocks = a->tiaOwed * 3;
		a->tiaOwed = 0;
		tiaClocks(a, clocks);
	}
}

static inline void cycle(struct A26* a) {
	if (a->wsync) {
		// WSYNC pulls RDY low until the line ends, and the CPU stops at its next read
		a->wsync = false;
		tiaCatchUp(a);
		if (a->tia.hctr && a->tia.hctr % 3 == 0) {
			int cycles = (TIA_LINE - a->tia.hctr) / 3;
			riotClocks(&a->riot, (uint32_t) cycles);
			tiaClocks(a, cycles * 3);
		}
		while (a->tia.hctr) {
			riotClock(&a->riot);
			tiaClocks(a, 3);
		}
	}
	riotClock(&a->riot);
	a->tiaOwed++;
	if (a->cart.scheme == A26_SCHEME_DPC) {
		tiaCatchUp(a);
	}
}

static inline uint8_t busRead(struct A26* a, uint16_t address) {
	cycle(a);
	address &= 0x1FFF;
	uint8_t value;
	a->lastWrite = false;
	if (address & 0x1000) {
		bool driven;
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
		a26CartWrite(a, address, value);
	} else if (!(address & 0x80)) {
		tiaCatchUp(a);
		tiaWrite(a, address, value);
	} else if (!(address & 0x200)) {
		a->riot.ram[address & 0x7F] = value;
	} else {
		riotWrite(&a->riot, address, value);
	}
	a26CartWatch(a, address, value);
}

#define M6502_BUS struct A26
#define M6502_RD(m, a) busRead(m, a)
#define M6502_WR(m, a, v) busWrite(m, a, v)
#define M6502_NAME(x) a26Cpu##x
#define M6502_CMOS 0
#include "cpu/m6502.inc"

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

static void* create(const struct AtrGame* game, char* error, size_t errorSize) {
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
		fprintf(stderr, "ports %s/%s, ", kinds[a->controller[0]], kinds[a->controller[1]]);
		fprintf(stderr, "board %s, %d lines, %s%s\n", a26CartName(a), a->lastLines, a->pal ? "PAL" : "NTSC",
			a->cpu.jammed ? ", CPU jammed" : "");
	}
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
	while (!a->frameDone && guard++ < 200000) {
		if (trace > 0) {
			trace--;
			fprintf(stderr, "%04X a%02X x%02X y%02X s%02X p%02X line %d h%d\n", a->cpu.pc, a->cpu.a, a->cpu.x,
				a->cpu.y, a->cpu.s, a->cpu.p, a->tia.line, a->tia.hctr);
		}
		a26CpuStep(a, &a->cpu);
		if (a->tiaOwed * 3 >= TIA_LINE - a->tia.hctr) {
			tiaCatchUp(a);
		}
	}
	tiaCatchUp(a);
	int lines = a->lastLines;
	// The first frames tell a PAL game from an NTSC one by their length
	if (a->detect && lines > 200) {
		a->detect--;
		a->detectPal += lines > 287 ? 1 : -1;
		if (!a->detect) {
			bool pal = a->detectPal > 0;
			if (pal != a->pal) {
				a->palColors |= pal;
				setRegion(a, pal);
			}
		}
	}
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
			out[x] = a->palette[in[x]];
		}
	}
	blipEnd(&a->blip, a->tia.frameClock);
	a->tia.frameClock = 0;
	a->frames++;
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

enum { STATE_SIZE = offsetof(struct A26, rowKept) };

static size_t stateSize(void* console) {
	return STATE_SIZE;
}

static bool stateSave(void* console, uint8_t* data) {
	tiaCatchUp(console);
	memcpy(data, console, STATE_SIZE);
	return true;
}

static bool stateLoad(void* console, const uint8_t* data, size_t size) {
	struct A26* a = console;
	if (size != STATE_SIZE) {
		return false;
	}
	uint8_t* rom = a->romCopy;
	memcpy(a, data, STATE_SIZE);
	a->romCopy = rom;
	a->cart.rom = rom;
	a->tiaOwed = 0;
	memset(a->rowKept, 0, sizeof(a->rowKept));
	return true;
}

static uint8_t* memory(void* console, enum AtrMemory which, size_t* size) {
	struct A26* a = console;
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
