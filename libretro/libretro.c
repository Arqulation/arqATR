/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "atr.h"
#include "files.h"
#include "libretro.h"
#include "options.h"
#include "osk.h"
#include "stickdpad.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The libretro core: one core for the four consoles, each game going to the console its file and
// folder name. The RetroPad is the console's controller; what it lacks (the 2600 and 5200 keypads)
// is on the keyboard too.

#ifndef ARQ_ATR_VERSION
#define ARQ_ATR_VERSION "1.6"
#endif

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static const struct AtrCore* core;
static void* console;
static uint8_t* gameData;
static size_t gameSize;
static uint8_t* bios;
static size_t biosSize;
static uint8_t* bios2;
static size_t bios2Size;
static char gameName[512];
static double lastFps;
// A frame rate other than the one the frontend was told, and the frames in a row it has held. The
// frontend restarts its video and audio for each new rate, so it hears of one only once it has held
// for RATE_HOLD frames: some 2600 games' frames are of uneven lengths.
static double newFps;
static int newFpsFrames;
enum { RATE_HOLD = 30 };
static int lastWidth, lastHeight;
static double lastAspect;
static bool held[4][16];
// The console's switches a button flips (difficulty, colour), kept between frames
static uint32_t switches;
// Where each player's 2600 paddle is turned to
static int paddle[4];

// RetroArch's device per port: the RetroPad leaves the game's own choice; the rest plug a 2600
// controller into that jack
enum { DEVICE_JOYSTICK, DEVICE_PADDLES, DEVICE_KEYPAD, DEVICE_DRIVING, DEVICE_GENESIS, DEVICE_KINDS };
#define DEVICE(n) RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, (n))
static unsigned portDevice[2] = { RETRO_DEVICE_JOYPAD, RETRO_DEVICE_JOYPAD };

static struct retro_core_option_v2_category optionCategories[] = {
	{ "system", "System", "How closely the consoles are followed, the TV standard, the computer and its ROMs." },
	{ "video", "Video", "The colours of the 2600's picture." },
	{ "input", "Input", "What is plugged into the 2600's ports, how the paddles turn, the left stick, and the Lynx's ComLynx cable." },
	{ "media", "Media and Saves", "The cartridge in the slot, and the 7800's High Score Cart." },
	{ NULL, NULL, NULL },
};

static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_atr_mode", "Mode", NULL,
		"Exact follows the consoles clock for clock. Balanced is faster: its timing can be a frame or so "
		"out, so a game's demo may play differently. Fast is fastest; its differences are too small to see "
		"or hear. Saved states load in any mode.",
		NULL, "system", { { "Fast", NULL }, { "Balanced", NULL }, { "Exact", NULL }, { NULL, NULL } }, "Fast" },
	{ "arq_atr_region", "Region", NULL, "The TV standard. Auto goes by the file's name and header, and on the 2600 by how many lines the game draws.",
		NULL, "system", { { "auto", "Auto" }, { "ntsc", "NTSC" }, { "pal", "PAL" }, { "secam", "SECAM (2600)" }, { NULL, NULL } }, "auto" },
	{ "arq_atr_a8_machine", "Atari 8-Bit Computer", NULL, "The 800XL suits most games; the 130XE adds 64K of banked RAM; the 800 (OS-B) is for the few older games the XL's OS breaks. Uses ATARIXL.ROM, or ATARIOSB.ROM for the 800, from the system folder, else the built-in AltirraOS. Applies when a game next starts.",
		NULL, "system", { { "xl", "800XL (64K)" }, { "xe", "130XE (128K)" }, { "800", "800 (48K, OS-B)" }, { NULL, NULL } }, "xl" },
	{ "arq_atr_a8_basic", "Atari 8-Bit BASIC", NULL, "Auto turns BASIC on for a disk or tape with a saved BASIC program on it, and off for anything else. Uses ATARIBAS.ROM from the system folder, else the built-in Altirra BASIC, which runs programs faster than Atari's. Applies when a game next starts.",
		NULL, "system", { { "auto", "Auto" }, { "on", "On" }, { "off", "Off" }, { NULL, NULL } }, "auto" },
	{ "arq_atr_bios", "Lynx Boot ROM", NULL, "Start Lynx cartridges with Atari's boot ROM when lynxboot.img is in the system folder. Off, or without the file, arqATR's own starts them. Applies when a game next starts.",
		NULL, "system", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_atr_a78_bios", "7800 BIOS", NULL, "Run the BIOS at power-on, as the console does: the Atari logo, and on NTSC its check of the cartridge, before the game. Needs 7800 BIOS (U).rom, or 7800 BIOS (E).rom for PAL, in the system folder. A game the BIOS turns away starts without it. Applies when a game next starts.",
		NULL, "system", { { "off", "Off" }, { "on", "On" }, { NULL, NULL } }, "off" },
	{ "arq_atr_a26_palette", "2600 Palette", NULL, "The colours the 2600's games are shown in: worked out from the video signal, or the ones Stella or z26 use. Applies when a game next starts.",
		NULL, "video", { { "default", "Default" }, { "stella", "Stella" }, { "z26", "z26" }, { NULL, NULL } }, "default" },
	{ "arq_atr_a26_left", "2600 Left Controller", NULL, "What is plugged into the 2600's left port. Auto goes by the game. Applies when a game next starts.",
		NULL, "input", { { "auto", "Auto" }, { "joystick", "Joystick" }, { "paddles", "Paddles" }, { "keypad", "Keypad" }, { "driving", "Driving controller" }, { "genesis", "Genesis pad" }, { NULL, NULL } }, "auto" },
	{ "arq_atr_a26_right", "2600 Right Controller", NULL, "What is plugged into the 2600's right port. Auto goes by the game. Applies when a game next starts.",
		NULL, "input", { { "auto", "Auto" }, { "joystick", "Joystick" }, { "paddles", "Paddles" }, { "keypad", "Keypad" }, { "driving", "Driving controller" }, { "genesis", "Genesis pad" }, { NULL, NULL } }, "auto" },
	{ "arq_atr_paddle", "2600 Paddles", NULL, "Turning: the stick, D-pad and mouse turn the paddle while held or moved. Position: the stick's position is the knob's, end to end.",
		NULL, "input", { { "relative", "Turning" }, { "absolute", "Position" }, { NULL, NULL } }, "relative" },
	{ "arq_atr_left_stick_dpad", "Left Stick as D-Pad", NULL, "The left stick presses the D-pad too. Off: the game ignores the left stick. Paddles, the driving controller and the 5200's stick use it either way.",
		NULL, "input", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_atr_osk", "On-Screen Keyboard", NULL, "L3 opens a keyboard over the picture for the 8-bit computers, and a keypad for the 5200 and for a keypad in a 2600 port. The sticks move two highlights and L2 and R2 type; or the D-pad and A. Y holds a key down (Shift, Control), and L3 closes it.",
		NULL, "input", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_atr_osk_thumbs", "Two-Thumb Typing", NULL, "How two thumbs type on the on-screen keyboard. Buttons is for a pad without sticks: the D-pad moves the left highlight, A B X Y the right one, and L and R type. L2 deletes and R2 holds a key down.",
		NULL, "input", { { "sticks", "Sticks" }, { "buttons", "Buttons" }, { NULL, NULL } }, "sticks" },
	{ "arq_atr_osk_type", "Keyboard Typing Buttons", NULL, "Which buttons type the on-screen keyboard's highlighted keys. Auto is L2 and R2 with sticks, and L and R with two thumbs on the buttons. The other two then do what these did. Applies at once.",
		NULL, "input", { { "auto", "Auto" }, { "l_r", "L and R" }, { "l2_r2", "L2 and R2" }, { NULL, NULL } }, "auto" },
	{ "arq_atr_osk_opacity", "Keyboard Opacity", NULL, "How much of the picture the on-screen keyboard and keypads hide. Applies at once.",
		NULL, "input", { OSK_OPACITY_VALUES, { NULL, NULL } }, "50" },
	{ "arq_atr_osk_place", "Keyboard Position", NULL, "Where the on-screen keyboard and keypads are: Top is for what a game shows at the bottom of the picture. Applies at once.",
		NULL, "input", { { "bottom", "Bottom" }, { "top", "Top" }, { NULL, NULL } }, "bottom" },
	{ "arq_atr_lynx_link", "Lynx ComLynx Cable", NULL, "Two Lynxes joined by a ComLynx cable, side by side, for the games two people play over the cable; player 2's controller works the second. Applies when a game next starts.",
		NULL, "input", { { "off", "Off" }, { "two", "Two Lynxes" }, { NULL, NULL } }, "off" },
	{ "arq_atr_a78_hsc", "7800 High Score Cart", NULL, "Keeps the best scores of the 7800 games that look for it, in the game's save file. Built-in is arqATR's own; with the owner's name, a blank cart first asks for it, as Atari's does. Atari's needs hiscore.rom in the system folder. Off leaves it out. Applies when a game next starts.",
		NULL, "media", { { "builtin", "Built-in" }, { "builtin_owner", "Built-in, with the owner's name" }, { "atari", "Atari's" }, { "off", "Off" }, { NULL, NULL } }, "builtin" },
	{ "arq_atr_a52_chips", "5200 16K Cartridge", NULL, "A 16K 5200 game is one chip or two 8K chips. Auto tells by its code. Applies when a game next starts.",
		NULL, "media", { { "auto", "Auto" }, { "1", "One 16K chip" }, { "2", "Two 8K chips" }, { NULL, NULL } }, "auto" },
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};
static struct retro_core_options_v2 options = { optionCategories, optionDefinitions };

// The consoles ask for their options by their own names; "auto" is no value
static const char* coreOption(const char* key) {
	char name[64];
	snprintf(name, sizeof(name), "arq_atr_%s", key);
	const char* value = optionValue(environ_cb, name);
	return value && strcmp(value, "auto") ? value : NULL;
}

void retro_set_environment(retro_environment_t cb) {
	environ_cb = cb;
	struct retro_log_callback log;
	if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log)) {
		log_cb = log.log;
	}
	bool noGame = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
	optionsGive(cb, &options);
	static const struct retro_controller_description kinds[] = {
		{ "RetroPad (what the game wants)", RETRO_DEVICE_JOYPAD },
		{ "2600 joystick", DEVICE(DEVICE_JOYSTICK) },
		{ "2600 paddles", DEVICE(DEVICE_PADDLES) },
		{ "2600 keypad", DEVICE(DEVICE_KEYPAD) },
		{ "2600 driving controller", DEVICE(DEVICE_DRIVING) },
		{ "2600 Genesis pad", DEVICE(DEVICE_GENESIS) },
	};
	static const struct retro_controller_description pad[] = { { "RetroPad", RETRO_DEVICE_JOYPAD } };
	static const struct retro_controller_info info[] = {
		{ kinds, 6 }, { kinds, 6 }, { pad, 1 }, { pad, 1 }, { NULL, 0 },
	};
	cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*) info);
}

void retro_set_video_refresh(retro_video_refresh_t cb) {
	video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb) {
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
	audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb) {
	input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb) {
	input_state_cb = cb;
}

void retro_init(void) {
}

void retro_deinit(void) {
}

unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info* info) {
	memset(info, 0, sizeof(*info));
	info->library_name = "arqATR";
	info->library_version = ARQ_ATR_VERSION;
	info->valid_extensions = "a26|bin|a52|a78|lnx|lyx|o|bll|atr|atx|scp|xfd|car|rom|xex|cas|m3u";
	info->need_fullpath = false;
	info->block_extract = false;
}

static void currentVideo(struct AtrVideo* v) {
	memset(v, 0, sizeof(*v));
	core->video(console, v);
	if (!v->pixels || v->width <= 0 || v->height <= 0) {
		v->width = core->system == ATR_LYNX ? 160 : core->system == ATR_7800 ? 320 : core->system == ATR_5200 ? 384 : 160;
		v->height = core->system == ATR_LYNX ? 102 : 240;
		v->aspect = 4.0 / 3.0;
	}
}

// The largest picture of any console's
enum { PICTURE_WIDTH = 384, PICTURE_HEIGHT = 400 };

static void geometry(struct retro_game_geometry* g, const struct AtrVideo* v) {
	g->base_width = v->width;
	g->base_height = v->height;
	g->max_width = PICTURE_WIDTH;
	g->max_height = PICTURE_HEIGHT;
	g->aspect_ratio = (float) v->aspect;
}

void retro_get_system_av_info(struct retro_system_av_info* info) {
	memset(info, 0, sizeof(*info));
	struct AtrVideo v;
	currentVideo(&v);
	geometry(&info->geometry, &v);
	info->timing.fps = core->fps(console);
	info->timing.sample_rate = ATR_SAMPLE_RATE;
	lastFps = info->timing.fps;
	newFps = lastFps;
	newFpsFrames = 0;
	lastWidth = v.width;
	lastHeight = v.height;
	lastAspect = v.aspect;
}


static void plugPorts(void) {
	if (!console || !core->plug) {
		return;
	}
	for (int port = 0; port < 2; port++) {
		int kind = -1;
		for (int k = 0; k < DEVICE_KINDS; k++) {
			kind = portDevice[port] == (unsigned) DEVICE(k) ? k : kind;
		}
		core->plug(console, port, kind);
	}
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
	if (port < 2) {
		portDevice[port] = device;
		plugPorts();
	}
}

void retro_reset(void) {
	if (console) {
		core->reset(console, true);
	}
}

// The game's name without its folder or archive: RetroArch names a file in an archive "a.zip#b.bin"
static void baseName(const char* path, char* out, size_t size) {
	const char* hash = strrchr(path, '#');
	const char* from = hash ? hash + 1 : path;
	const char* slash = strrchr(from, '/');
	const char* back = strrchr(from, '\\');
	if (back && (!slash || back > slash)) {
		slash = back;
	}
	snprintf(out, size, "%s", slash ? slash + 1 : from);
}

static bool pathHas(const char* path, const char* word) {
	for (const char* p = path; *p; p++) {
		size_t i = 0;
		while (word[i] && tolower((unsigned char) p[i]) == word[i]) {
			i++;
		}
		if (!word[i]) {
			return true;
		}
	}
	return false;
}

// The console for a game: the folder it is in says it best (a bare .bin is a 2600 or a 7800 game),
// then what atrCoreFor finds in the file
static const struct AtrCore* coreFor(const char* path, const uint8_t* data, size_t size, const char* name) {
	char folder[1024] = "";
	const char* hash = strrchr(path, '#');
	size_t length = hash ? (size_t) (hash - path) : strlen(path);
	snprintf(folder, sizeof(folder), "%.*s", (int) length, path);
	char* slash = strrchr(folder, '/');
	if (slash) {
		*slash = 0;
	}
	const struct AtrCore* found = atrCoreFor(data, size, name);
	// A frontend that unpacks an archive itself may give the archive's own name: with nothing else to
	// go by, what was in it is told as a bare .bin is
	const char* dot = strrchr(name, '.');
	if (!found && dot && pathHas(dot, ".zip")) {
		found = atrCoreFor(data, size, "game.bin");
	}
	// The 8-bit computers' bare cartridges are .bin and .rom too
	if (found != &a8Core && (pathHas(folder, "atari800") || pathHas(folder, "atarixe") || pathHas(folder, "xegs")
		|| pathHas(folder, "atari 8") || pathHas(folder, "a800"))) {
		return &a8Core;
	}
	if (found == &a26Core || !found) {
		if (pathHas(folder, "7800")) {
			return &a78Core;
		}
		if (pathHas(folder, "5200")) {
			return &a52Core;
		}
		if (pathHas(folder, "lynx")) {
			return &lynxCore;
		}
	}
	return found;
}

static void message(const char* text) {
	struct retro_message m = { text, 180 };
	environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &m);
}

static void loadBios(enum AtrRegion region) {
	free(bios);
	bios = NULL;
	biosSize = 0;
	const char* names[3] = { NULL, NULL, NULL };
	if (core->system == ATR_5200) {
		names[0] = "5200.rom";
	} else if (core->system == ATR_LYNX && !optionIs(environ_cb, "arq_atr_bios", "disabled")) {
		names[0] = "lynxboot.img";
	} else if (core->system == ATR_800) {
		names[0] = optionIs(environ_cb, "arq_atr_a8_machine", "800") ? "ATARIOSB.ROM" : "ATARIXL.ROM";
	} else if (core->system == ATR_7800 && optionIs(environ_cb, "arq_atr_a78_bios", "on")) {
		// The game's TV system as the core tells it: the option, the header, then the name
		bool header = gameSize >= 128 && !memcmp(gameData + 1, "ATARI7800", 9);
		bool pal = region == ATR_REGION_PAL || (region == ATR_REGION_AUTO
			&& ((header && (gameData[57] & 1)) || pathHas(gameName, "(pal") || pathHas(gameName, "(europe")));
		names[0] = pal ? "7800 BIOS (E).rom" : "7800 BIOS (U).rom";
	}
	free(bios2);
	bios2 = NULL;
	bios2Size = 0;
	const char* dir = NULL;
	if (core->system == ATR_7800 && optionIs(environ_cb, "arq_atr_a78_hsc", "atari")) {
		char path[1024];
		if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir) {
			snprintf(path, sizeof(path), "%s/%s", dir, "hiscore.rom");
			bios2 = arqReadFile(path, &bios2Size);
		}
		if (bios2Size != 4096) {
			message("arqATR: hiscore.rom isn't a 4K file in the system folder; using the built-in High Score Cart");
		}
	}
	if (!names[0] || !environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) || !dir) {
		return;
	}
	for (int i = 0; names[i] && !bios; i++) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
		bios = arqReadFile(path, &biosSize);
	}
	if (!bios && core->system == ATR_5200) {
		message("arqATR: 5200.rom isn't in the system folder; using arqATR's own BIOS");
	}
	if (!bios && core->system == ATR_7800) {
		message("arqATR: the 7800 BIOS isn't in the system folder; the game starts without it");
	}
	if (!bios && core->system == ATR_800) {
		char text[128];
		snprintf(text, sizeof(text), "arqATR: %s isn't in the system folder; using the built-in AltirraOS", names[0]);
		message(text);
	}
	if (core->system == ATR_800) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/%s", dir, "ATARIBAS.ROM");
		bios2 = arqReadFile(path, &bios2Size);
	}
}

// Where the console's memory sits in the CPU's address space, as RetroAchievements and the
// frontend's cheat search read it (rcheevos' console tables give the layout each expects)
static struct retro_memory_descriptor descriptors[8];
static unsigned descriptorCount;

static void describe(uint8_t* ptr, size_t offset, size_t start, size_t length) {
	if (ptr && descriptorCount < 8) {
		descriptors[descriptorCount++] = (struct retro_memory_descriptor) { .flags = RETRO_MEMDESC_SYSTEM_RAM,
			.ptr = ptr, .offset = offset, .start = start, .len = length };
	}
}

static void describeMemory(void) {
	descriptorCount = 0;
	size_t size = 0, cartSize = 0;
	uint8_t* ram = core->memory ? core->memory(console, ATR_MEMORY_RAM, &size) : NULL;
	uint8_t* cart = core->memory ? core->memory(console, ATR_MEMORY_CART_RAM, &cartSize) : NULL;
	switch (core->system) {
	case ATR_2600:
		// The RIOT's 128 bytes at $80
		describe(ram, 0, 0x80, size);
		break;
	case ATR_7800:
		// $1800-$27FF; pages zero and one ($40-$FF, $140-$1FF) are $2040 and $2140, and $2800 is
		// $2000 again
		describe(ram, 0, 0x1800, 0x1000);
		describe(ram, 0x840, 0x40, 0xC0);
		describe(ram, 0x940, 0x140, 0xC0);
		describe(ram, 0x800, 0x2800, 0x800);
		if (cart && cartSize == 0x2000) {
			describe(cart, 0, 0x4000, 0x2000);
			describe(cart, 0, 0x6000, 0x2000);
		} else if (cart) {
			describe(cart, 0, 0x4000, cartSize);
		}
		break;
	case ATR_LYNX:
		// All of RAM up to the hardware's pages
		describe(ram, 0, 0, size < 0xFC00 ? size : 0xFC00);
		break;
	default:
		describe(ram, 0, 0, size);
		break;
	}
	struct retro_memory_map map = { descriptors, descriptorCount };
	environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);
	bool achievements = core->system != ATR_5200;
	environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &achievements);
}

// The byte at a CPU address, if it is RAM
static uint8_t* addressed(unsigned address) {
	for (unsigned i = 0; i < descriptorCount; i++) {
		const struct retro_memory_descriptor* d = &descriptors[i];
		if (address >= d->start && address < d->start + d->len) {
			return (uint8_t*) d->ptr + d->offset + (address - d->start);
		}
	}
	return NULL;
}

// Cheats: codes of "address:value" (hex; "address value", "addressvalue" with six digits, and
// several joined by "+" too), each value written to RAM every frame, as on a Game Genie-less
// console a RAM cheat is
enum { CHEATS_MOST = 256 };
static struct {
	uint16_t address;
	uint8_t value;
} cheats[CHEATS_MOST];
static int cheatCount;

static void addCheats(const char* code) {
	char text[512];
	snprintf(text, sizeof(text), "%s", code);
	for (char* part = strtok(text, "+,;"); part && cheatCount < CHEATS_MOST; part = strtok(NULL, "+,;")) {
		char digits[16];
		int n = 0;
		for (char* c = part; *c && n < 15; c++) {
			if (isxdigit((unsigned char) *c)) {
				digits[n++] = *c;
			} else if (n && (*c == ':' || *c == ' ' || *c == '=' || *c == '-')) {
				digits[n++] = ':';
			}
		}
		digits[n] = 0;
		unsigned address, value;
		char* colon = strchr(digits, ':');
		if (colon) {
			*colon = 0;
			address = (unsigned) strtoul(digits, NULL, 16);
			value = (unsigned) strtoul(colon + 1, NULL, 16);
		} else if (n == 6) {
			value = (unsigned) strtoul(digits + 4, NULL, 16);
			digits[4] = 0;
			address = (unsigned) strtoul(digits, NULL, 16);
		} else {
			if (log_cb) {
				log_cb(RETRO_LOG_WARN, "arqATR: cheat \"%s\" isn't address:value\n", part);
			}
			continue;
		}
		if (!addressed(address)) {
			if (log_cb) {
				log_cb(RETRO_LOG_WARN, "arqATR: cheat address %04X isn't RAM\n", address);
			}
			continue;
		}
		cheats[cheatCount].address = (uint16_t) address;
		cheats[cheatCount++].value = (uint8_t) value;
	}
}

static void applyCheats(void) {
	for (int i = 0; i < cheatCount; i++) {
		uint8_t* byte = addressed(cheats[i].address);
		if (byte) {
			*byte = cheats[i].value;
		}
	}
}

// The on-screen keyboard's pages: the computers' keyboard, whose keys are POKEY's codes, and the keypads, whose
// keys are numbered from the first (1 2 3, 4 5 6, 7 8 9, * 0 #). After \n is what a key types with Shift (osk.h).
enum { OSK_KEY, OSK_SHIFT, OSK_CONTROL, OSK_CONSOLE, OSK_LEFT_PAD, OSK_RIGHT_PAD, OSK_TARGETS };
static const struct OskKey computerKeys[] = {
	{ "START", 0, 0, 5, OSK_CONSOLE, 1 }, { "SELECT", 0, 5, 5, OSK_CONSOLE, 2 }, { "OPTION", 0, 10, 5, OSK_CONSOLE, 4 },
	{ "HELP", 0, 15, 5, OSK_KEY, 0x11 }, { "BREAK", 0, 20, 5, OSK_CONSOLE, 16 }, { "RESET", 0, 25, 6, OSK_CONSOLE, 8 },
	{ "ESC", 1, 0, 3, OSK_KEY, 0x1C }, { "1\n!", 1, 3, 2, OSK_KEY, 0x1F }, { "2\n\"", 1, 5, 2, OSK_KEY, 0x1E },
	{ "3\n#", 1, 7, 2, OSK_KEY, 0x1A }, { "4\n$", 1, 9, 2, OSK_KEY, 0x18 }, { "5\n%", 1, 11, 2, OSK_KEY, 0x1D },
	{ "6\n&", 1, 13, 2, OSK_KEY, 0x1B }, { "7\n'", 1, 15, 2, OSK_KEY, 0x33 }, { "8\n@", 1, 17, 2, OSK_KEY, 0x35 },
	{ "9\n(", 1, 19, 2, OSK_KEY, 0x30 }, { "0\n)", 1, 21, 2, OSK_KEY, 0x32 }, { "<\nCLR", 1, 23, 2, OSK_KEY, 0x36 },
	{ ">\nINS", 1, 25, 2, OSK_KEY, 0x37 }, { "BKSP", 1, 27, 4, OSK_KEY, 0x34 },
	{ "TAB", 2, 0, 3, OSK_KEY, 0x2C }, { "Q", 2, 3, 2, OSK_KEY, 0x2F }, { "W", 2, 5, 2, OSK_KEY, 0x2E },
	{ "E", 2, 7, 2, OSK_KEY, 0x2A }, { "R", 2, 9, 2, OSK_KEY, 0x28 }, { "T", 2, 11, 2, OSK_KEY, 0x2D },
	{ "Y", 2, 13, 2, OSK_KEY, 0x2B }, { "U", 2, 15, 2, OSK_KEY, 0x0B }, { "I", 2, 17, 2, OSK_KEY, 0x0D },
	{ "O", 2, 19, 2, OSK_KEY, 0x08 }, { "P", 2, 21, 2, OSK_KEY, 0x0A }, { "-\n_", 2, 23, 2, OSK_KEY, 0x0E },
	{ "=\n|", 2, 25, 2, OSK_KEY, 0x0F }, { "RETURN", 2, 27, 4, OSK_KEY, 0x0C },
	{ "CTRL", 3, 0, 4, OSK_CONTROL, 0 }, { "A", 3, 4, 2, OSK_KEY, 0x3F }, { "S", 3, 6, 2, OSK_KEY, 0x3E },
	{ "D", 3, 8, 2, OSK_KEY, 0x3A }, { "F", 3, 10, 2, OSK_KEY, 0x38 }, { "G", 3, 12, 2, OSK_KEY, 0x3D },
	{ "H", 3, 14, 2, OSK_KEY, 0x39 }, { "J", 3, 16, 2, OSK_KEY, 0x01 }, { "K", 3, 18, 2, OSK_KEY, 0x05 },
	{ "L", 3, 20, 2, OSK_KEY, 0x00 }, { ";\n:", 3, 22, 2, OSK_KEY, 0x02 }, { "+\n\\", 3, 24, 2, OSK_KEY, 0x06 },
	{ "*\n\3", 3, 26, 2, OSK_KEY, 0x07 }, { "CAPS", 3, 28, 3, OSK_KEY, 0x3C },
	{ "SHIFT\n\1", 4, 0, 5, OSK_SHIFT, 0 }, { "Z", 4, 5, 2, OSK_KEY, 0x17 }, { "X", 4, 7, 2, OSK_KEY, 0x16 },
	{ "C", 4, 9, 2, OSK_KEY, 0x12 }, { "V", 4, 11, 2, OSK_KEY, 0x10 }, { "B", 4, 13, 2, OSK_KEY, 0x15 },
	{ "N", 4, 15, 2, OSK_KEY, 0x23 }, { "M", 4, 17, 2, OSK_KEY, 0x25 }, { ",\n[", 4, 19, 2, OSK_KEY, 0x20 },
	{ ".\n]", 4, 21, 2, OSK_KEY, 0x22 }, { "/\n?", 4, 23, 2, OSK_KEY, 0x26 }, { "INV", 4, 25, 3, OSK_KEY, 0x27 },
	{ "SHF\n\1", 4, 28, 3, OSK_SHIFT, 1 },
	// (The arrows are control with - = + *)
	{ "SPACE", 5, 0, 19, OSK_KEY, 0x21 }, { "{", 5, 19, 3, OSK_KEY, 0x86 }, { "~", 5, 22, 3, OSK_KEY, 0x8F },
	{ "^", 5, 25, 3, OSK_KEY, 0x8E }, { "}", 5, 28, 3, OSK_KEY, 0x87 },
};
#define KEYPAD(row, target) \
	{ "1", row, 0, 2, target, 0 }, { "2", row, 2, 2, target, 1 }, { "3", row, 4, 2, target, 2 }, \
	{ "4", row + 1, 0, 2, target, 3 }, { "5", row + 1, 2, 2, target, 4 }, { "6", row + 1, 4, 2, target, 5 }, \
	{ "7", row + 2, 0, 2, target, 6 }, { "8", row + 2, 2, 2, target, 7 }, { "9", row + 2, 4, 2, target, 8 }, \
	{ "*", row + 3, 0, 2, target, 9 }, { "0", row + 3, 2, 2, target, 10 }, { "#", row + 3, 4, 2, target, 11 }
static const struct OskKey leftPadKeys[] = { KEYPAD(0, OSK_LEFT_PAD) };
static const struct OskKey rightPadKeys[] = { KEYPAD(0, OSK_RIGHT_PAD) };
// The 5200's has three more keys above the numbers (bits 12 to 14 as the console has them)
static const struct OskKey controllerKeys[] = {
	{ "START", 0, 0, 2, OSK_LEFT_PAD, 12 }, { "PAUSE", 0, 2, 2, OSK_LEFT_PAD, 13 }, { "RESET", 0, 4, 2, OSK_LEFT_PAD, 14 },
	KEYPAD(1, OSK_LEFT_PAD),
};
#undef KEYPAD
#define PAGE(title, keys, erase, enter) { title, keys, sizeof(keys) / sizeof(*keys), erase, enter }
static const struct OskPage computerPage = PAGE("KEYBOARD", computerKeys, "BKSP", "RETURN");
static const struct OskPage leftPadPage = PAGE("LEFT KEYPAD", leftPadKeys, NULL, NULL);
static const struct OskPage rightPadPage = PAGE("RIGHT KEYPAD", rightPadKeys, NULL, NULL);
static const struct OskPage controllerPage = PAGE("KEYPAD", controllerKeys, NULL, "START");
#undef PAGE

// The pages for what is plugged in now
static void useOsk(void) {
	const struct OskPage* pages[2];
	unsigned count = 0;
	if (console && !optionIs(environ_cb, "arq_atr_osk", "disabled")) {
		if (core->system == ATR_800) {
			pages[count++] = &computerPage;
		} else if (core->system == ATR_5200) {
			pages[count++] = &controllerPage;
		} else if (core->system == ATR_2600) {
			if (core->device(console, 0) == ATR_KEYPAD) {
				pages[count++] = &leftPadPage;
			}
			if (core->device(console, 1) == ATR_KEYPAD) {
				pages[count++] = &rightPadPage;
			}
		}
	}
	oskUse(pages, count);
	oskPadThumbs(optionIs(environ_cb, "arq_atr_osk_thumbs", "buttons"));
	oskTypeWith(optionIs(environ_cb, "arq_atr_osk_type", "l_r") ? OSK_TYPE_L_R
		: optionIs(environ_cb, "arq_atr_osk_type", "l2_r2") ? OSK_TYPE_L2_R2 : OSK_TYPE_AUTO);
	oskAtTop(optionIs(environ_cb, "arq_atr_osk_place", "top"));
	const char* const opacity = optionValue(environ_cb, "arq_atr_osk_opacity");
	oskOpacity(opacity ? (unsigned) atoi(opacity) : 50);
}

// The keys held on it this frame, as bits from each target's first; and the computers' key, with POKEY's code
static uint32_t oskKeys[OSK_TARGETS];
static uint16_t oskCode;
static void pressOsk(const struct OskKey* k) {
	if (k->target != OSK_KEY) {
		oskKeys[k->target] |= k->target == OSK_CONSOLE ? k->code : 1u << k->code;
	} else if (!oskCode) {
		oskCode = (uint16_t) (0x100 | k->code);
	}
}

// What each player's left stick does, as the frontend was last told
enum StickUse { STICK_NOTHING, STICK_DPAD, STICK_PADDLE, STICK_WHEEL, STICK_ANALOG };
static enum StickUse stickUse[4];

// Works out what each player's left stick does now
static void findStickUse(enum StickUse use[4]) {
	enum StickUse const dpad = optionIs(environ_cb, "arq_atr_left_stick_dpad", "disabled") ? STICK_NOTHING : STICK_DPAD;
	for (int i = 0; i < 4; i++) {
		use[i] = core->system == ATR_5200 ? STICK_ANALOG
			: core->system == ATR_800 ? (core->device(console, i) == ATR_PADDLES ? STICK_PADDLE : dpad)
			: core->system != ATR_2600 && i < 2 ? dpad : STICK_NOTHING;
	}
	if (core->system == ATR_2600) {
		// Players go to the ports in order, as in read2600
		int player = 0;
		for (int port = 0; port < 2; port++) {
			switch (core->device(console, port)) {
			case ATR_PADDLES:
				use[player++] = STICK_PADDLE;
				use[player++] = STICK_PADDLE;
				break;
			case ATR_DRIVING: use[player++] = STICK_WHEEL; break;
			case ATR_KEYPAD: use[player++] = STICK_NOTHING; break;
			default: use[player++] = dpad; break;
			}
		}
	}
}

static void describeInput(void) {
#define D(port, id, text) { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_##id, text }
#define PAD(port) D(port, UP, "Up"), D(port, DOWN, "Down"), D(port, LEFT, "Left"), D(port, RIGHT, "Right")
	static const struct retro_input_descriptor a26[] = {
		PAD(0), D(0, B, "Fire"), D(0, A, "Second button (Genesis pad)"), D(0, START, "Reset"), D(0, SELECT, "Select"),
		D(0, L, "Left difficulty A/B"), D(0, R, "Right difficulty A/B"), D(0, L2, "Colour / B&W"),
		PAD(1), D(1, B, "Fire"), D(1, A, "Second button (Genesis pad)"),
		D(2, LEFT, "Left"), D(2, RIGHT, "Right"), D(2, B, "Fire (paddle)"), D(2, A, "Fire (paddle)"),
		D(3, LEFT, "Left"), D(3, RIGHT, "Right"), D(3, B, "Fire (paddle)"), D(3, A, "Fire (paddle)"),
		{ 0, 0, 0, 0, NULL },
	};
#define A52(port) PAD(port), D(port, B, "Bottom fire"), D(port, A, "Top fire"), D(port, START, "Start"), \
	D(port, SELECT, "Pause"), D(port, R3, "Reset"), D(port, X, "*"), D(port, Y, "#"), D(port, L, "1"), \
	D(port, R, "2"), D(port, L2, "3"), D(port, R2, "0")
	static const struct retro_input_descriptor a52[] = { A52(0), A52(1), A52(2), A52(3), { 0, 0, 0, 0, NULL } };
	static const struct retro_input_descriptor a78[] = {
		PAD(0), D(0, B, "Left button"), D(0, A, "Right button"), D(0, START, "Reset"), D(0, SELECT, "Select"),
		D(0, X, "Pause"), D(0, L, "Left difficulty A/B"), D(0, R, "Right difficulty A/B"),
		PAD(1), D(1, B, "Left button"), D(1, A, "Right button"), { 0, 0, 0, 0, NULL },
	};
	static const struct retro_input_descriptor lynx[] = {
		PAD(0), D(0, A, "A"), D(0, B, "B"), D(0, L, "Option 1"), D(0, R, "Option 2"), D(0, START, "Pause"),
		PAD(1), D(1, A, "A (second Lynx)"), D(1, B, "B (second Lynx)"), D(1, L, "Option 1 (second Lynx)"),
		D(1, R, "Option 2 (second Lynx)"), D(1, START, "Pause (second Lynx)"),
		{ 0, 0, 0, 0, NULL },
	};
	static const struct retro_input_descriptor a8[] = {
		PAD(0), D(0, B, "Fire"), D(0, A, "Fire"), D(0, START, "Start"), D(0, SELECT, "Select"), D(0, X, "Option"),
		D(0, Y, "Space"), D(0, R, "Return"), D(0, L2, "Reset"),
		PAD(1), D(1, B, "Fire"), D(1, A, "Fire"), PAD(2), D(2, B, "Fire"), D(2, A, "Fire"),
		PAD(3), D(3, B, "Fire"), D(3, A, "Fire"), { 0, 0, 0, 0, NULL },
	};
	const struct retro_input_descriptor* list[] = { a26, a52, a78, lynx, a8 };
	// Then the left sticks by what they do
	static const char* const names[][2] = {
		[STICK_DPAD] = { "Left / Right", "Up / Down" }, [STICK_PADDLE] = { "Paddle", NULL },
		[STICK_WHEEL] = { "Wheel", NULL }, [STICK_ANALOG] = { "Stick X", "Stick Y" },
	};
	static struct retro_input_descriptor all[80];
	size_t count = 0;
	for (const struct retro_input_descriptor* from = list[core->system]; from->description; from++) {
		all[count++] = *from;
	}
	for (unsigned port = 0; port < 4; port++) {
		for (unsigned id = RETRO_DEVICE_ID_ANALOG_X; id <= RETRO_DEVICE_ID_ANALOG_Y; id++) {
			if (names[stickUse[port]][id]) {
				all[count++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, id,
					names[stickUse[port]][id] };
			}
		}
	}
	if (oskHas()) {
		all[count++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "On-Screen Keyboard" };
	}
	all[count] = (struct retro_input_descriptor) { 0, 0, 0, 0, NULL };
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, all);
#undef D
#undef PAD
#undef A52
}

// Disc Control on the 8-bit computers: the images that can go in drive 1. The disk the game came on, or a
// playlist's disks; then the save disk; then any the frontend adds
#define DISKS_MOST 32
#define DISK_NONE (~0u)
static struct Disk {
	char* path; // NULL for the save disk and for a slot added but not yet filled
	bool save, started; // started: the game's one disk, loaded by itself
} disks[DISKS_MOST];
static unsigned diskTotal;
static unsigned diskIndex;
static unsigned diskInside; // the image the console holds as the game's disk, or DISK_NONE
static bool diskOut;

static void forgetDisks(void) {
	for (unsigned i = 0; i < diskTotal; i++) {
		free(disks[i].path);
	}
	memset(disks, 0, sizeof(disks));
	diskTotal = diskIndex = diskInside = 0;
	diskOut = false;
}

// (the last place is left for the save disk)
static bool addDisk(const char* folder, const char* name) {
	if (diskTotal == DISKS_MOST - 1) {
		return false;
	}
	bool const whole = !*folder || name[0] == '/' || name[0] == '\\' || (name[0] && name[1] == ':');
	size_t const length = (whole ? 0 : strlen(folder) + 1) + strlen(name) + 1;
	char* path = malloc(length);
	if (!path) {
		return false;
	}
	snprintf(path, length, "%s%s%s", whole ? "" : folder, whole ? "" : "/", name);
	disks[diskTotal++].path = path;
	return true;
}

static bool isPlaylist(const char* path) {
	size_t const length = strlen(path);
	const char* end = length > 4 ? path + length - 4 : "";
	return end[0] == '.' && tolower((unsigned char) end[1]) == 'm' && end[2] == '3' && tolower((unsigned char) end[3]) == 'u';
}

// A playlist names a disk on each line, beside itself unless the name is a whole path. The first is then
// loaded in its place: it is left in gameData.
static bool openPlaylist(const char* path) {
	char folder[1024];
	snprintf(folder, sizeof(folder), "%s", path);
	char* slash = strrchr(folder, '/');
	char* back = strrchr(folder, '\\');
	slash = back && (!slash || back > slash) ? back : slash;
	*(slash ? slash : folder) = 0;
	// (past the byte order mark some editors put first)
	for (size_t at = gameSize >= 3 && !memcmp(gameData, "\xEF\xBB\xBF", 3) ? 3 : 0; at < gameSize;) {
		size_t end = at;
		while (end < gameSize && gameData[end] != '\n') {
			end++;
		}
		size_t last = end;
		while (last > at && isspace(gameData[last - 1])) {
			last--;
		}
		if (last > at && gameData[at] != '#') {
			char name[1024];
			snprintf(name, sizeof(name), "%.*s", (int) (last - at), (const char*) gameData + at);
			addDisk(folder, name);
		}
		at = end + 1;
	}
	free(gameData);
	gameData = diskTotal ? arqReadFile(disks[0].path, &gameSize) : NULL;
	return gameData && gameSize;
}

// Puts the picked image in drive 1, reading it first when the console holds another
static bool diskPut(void) {
	if (diskOut || diskIndex >= diskTotal) {
		return core->insertDisk(console, -1);
	}
	if (disks[diskIndex].save) {
		return core->insertDisk(console, 1);
	}
	if (diskIndex != diskInside) {
		// The disk the game started on is still in memory, and may have no file of its own (in an archive)
		bool const started = disks[diskIndex].started;
		size_t size = gameSize;
		uint8_t* data = started ? gameData : disks[diskIndex].path ? arqReadFile(disks[diskIndex].path, &size) : NULL;
		bool const ok = data && core->loadDisk(console, data, size);
		if (!started) {
			free(data);
		}
		if (!ok) {
			message("arqATR: that disk can't be read");
			core->insertDisk(console, -1);
			return false;
		}
		diskInside = diskIndex;
	}
	return core->insertDisk(console, 0);
}

static bool diskSetEject(bool out) {
	diskOut = out;
	return diskPut();
}

static bool diskGetEject(void) {
	return diskOut;
}

static unsigned diskGetIndex(void) {
	return diskIndex;
}

// An index past the last one is an empty drive
static bool diskSetIndex(unsigned index) {
	diskIndex = index;
	return diskOut || diskPut();
}

static unsigned diskCount(void) {
	return diskTotal;
}

static bool diskReplace(unsigned index, const struct retro_game_info* info) {
	if (index >= diskTotal || disks[index].save || (info && !info->path)) {
		return false;
	}
	if (!info) {
		// The image leaves the list
		free(disks[index].path);
		memmove(&disks[index], &disks[index + 1], (--diskTotal - index) * sizeof(disks[0]));
		memset(&disks[diskTotal], 0, sizeof(disks[0]));
		diskIndex -= diskIndex > index;
		if (diskInside != DISK_NONE) {
			diskInside = diskInside == index ? DISK_NONE : diskInside - (diskInside > index);
		}
		return true;
	}
	size_t const length = strlen(info->path) + 1;
	char* path = malloc(length);
	if (!path) {
		return false;
	}
	memcpy(path, info->path, length);
	free(disks[index].path);
	disks[index] = (struct Disk) { .path = path };
	diskInside = diskInside == index ? DISK_NONE : diskInside;
	return true;
}

static bool diskAdd(void) {
	if (diskTotal == DISKS_MOST) {
		return false;
	}
	disks[diskTotal++] = (struct Disk) { 0 };
	return true;
}

static bool diskInitial(unsigned index, const char* path) {
	return false;
}

static bool diskPath(unsigned index, char* path, size_t length) {
	if (index >= diskTotal || !disks[index].path || !length) {
		return false;
	}
	snprintf(path, length, "%s", disks[index].path);
	return true;
}

static bool diskLabel(unsigned index, char* label, size_t length) {
	if (index >= diskTotal || !length) {
		return false;
	}
	if (disks[index].save || disks[index].started) {
		snprintf(label, length, "%s", disks[index].save ? "Save disk" : "Game disk");
	} else if (disks[index].path) {
		baseName(disks[index].path, label, length);
		char* dot = strrchr(label, '.');
		if (dot) {
			*dot = 0;
		}
	} else {
		return false;
	}
	return true;
}

static void offerDisks(const char* path) {
	if (!core->insertDisk || !core->insertDisk(console, 0)) {
		return;
	}
	if (!diskTotal && addDisk("", path)) {
		disks[0].started = true;
	}
	diskAdd();
	disks[diskTotal - 1].save = true;
	unsigned version = 0;
	if (environ_cb(RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &version) && version >= 1) {
		struct retro_disk_control_ext_callback ext = { diskSetEject, diskGetEject, diskGetIndex, diskSetIndex, diskCount,
			diskReplace, diskAdd, diskInitial, diskPath, diskLabel };
		environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &ext);
	} else {
		struct retro_disk_control_callback basic = { diskSetEject, diskGetEject, diskGetIndex, diskSetIndex, diskCount,
			diskReplace, diskAdd };
		environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &basic);
	}
}

bool retro_load_game(const struct retro_game_info* game) {
	if (!game || !game->data || !game->size) {
		return false;
	}
	enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
		return false;
	}
	const char* path = game->path ? game->path : "";
	baseName(path, gameName, sizeof(gameName));
	gameSize = game->size;
	gameData = malloc(gameSize);
	memcpy(gameData, game->data, gameSize);
	forgetDisks();
	if (isPlaylist(path)) {
		if (!openPlaylist(path)) {
			message("arqATR: the playlist's first disk can't be read");
			return false;
		}
		path = disks[0].path;
		baseName(path, gameName, sizeof(gameName));
	}
	core = coreFor(path, gameData, gameSize, gameName);
	if (!core) {
		message("arqATR: this file isn't a game for any console it runs");
		return false;
	}
	const char* r = optionValue(environ_cb, "arq_atr_region");
	enum AtrRegion region = !r || !strcmp(r, "auto") ? ATR_REGION_AUTO : !strcmp(r, "pal") ? ATR_REGION_PAL
		: !strcmp(r, "secam") ? ATR_REGION_SECAM : ATR_REGION_NTSC;
	loadBios(region);
	struct AtrGame g = { .data = gameData, .size = gameSize, .name = gameName, .bios = bios, .biosSize = biosSize, .bios2 = bios2, .bios2Size = bios2Size,
		.region = region, .option = coreOption };
	char error[256] = "";
	console = core->create(&g, error, sizeof(error));
	if (!console) {
		char text[320];
		snprintf(text, sizeof(text), "arqATR: %s", error[0] ? error : "the game didn't load");
		message(text);
		if (log_cb) {
			log_cb(RETRO_LOG_ERROR, "%s\n", text);
		}
		free(gameData);
		gameData = NULL;
		return false;
	}
	if (log_cb) {
		log_cb(RETRO_LOG_INFO, "arqATR: %s, %s%s\n", core->name, gameName, bios ? " with its BIOS" : "");
	}
	switches = 0;
	memset(held, 0, sizeof(held));
	memset(paddle, 0, sizeof(paddle));
	describeMemory();
	cheatCount = 0;
	plugPorts();
	findStickUse(stickUse);
	useOsk();
	describeInput();
	offerDisks(path);
	return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info* info, size_t num) {
	return false;
}

void retro_unload_game(void) {
	if (console) {
		core->destroy(console);
	}
	console = NULL;
	oskUse(NULL, 0);
	free(gameData);
	gameData = NULL;
	free(bios);
	bios = NULL;
	free(bios2);
	bios2 = NULL;
	forgetDisks();
}

unsigned retro_get_region(void) {
	return console && core->fps(console) < 55 ? RETRO_REGION_PAL : RETRO_REGION_NTSC;
}

// (Pad 1 is the on-screen keyboard's while that is open)
static bool button(unsigned port, unsigned id) {
	return !(port == 0 && oskTakesPad()) && input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, id) != 0;
}

// True once when the button goes down
static bool pressed(unsigned port, unsigned id) {
	bool now = button(port, id);
	bool was = held[port][id];
	held[port][id] = now;
	return now && !was;
}

static int16_t axis(unsigned port, unsigned index, unsigned id) {
	return port == 0 && oskTakesPad() ? 0 : input_state_cb(port, RETRO_DEVICE_ANALOG, index, id);
}

static bool key(unsigned k) {
	return input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, k) != 0;
}

// The D-pad's directions, and the left stick's where it stands for the D-pad
static uint32_t stick(unsigned port, uint32_t up, uint32_t down, uint32_t left, uint32_t right) {
	unsigned const held = stickUse[port] == STICK_DPAD && !(port == 0 && oskTakesPad()) ? stickDpadHeld(input_state_cb, port) : 0;
	return (held & 1u << RETRO_DEVICE_ID_JOYPAD_UP || button(port, RETRO_DEVICE_ID_JOYPAD_UP) ? up : 0)
		| (held & 1u << RETRO_DEVICE_ID_JOYPAD_DOWN || button(port, RETRO_DEVICE_ID_JOYPAD_DOWN) ? down : 0)
		| (held & 1u << RETRO_DEVICE_ID_JOYPAD_LEFT || button(port, RETRO_DEVICE_ID_JOYPAD_LEFT) ? left : 0)
		| (held & 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT || button(port, RETRO_DEVICE_ID_JOYPAD_RIGHT) ? right : 0);
}

// A keypad's twelve keys from the keyboard (1 2 3, 4 5 6, 7 8 9, * 0 #), as bits from the first
static uint32_t keypad(const unsigned keys[12]) {
	uint32_t bits = 0;
	for (int i = 0; i < 12; i++) {
		bits |= key(keys[i]) ? 1u << i : 0;
	}
	return bits;
}

// The 2600's switches: buttons that flip them, as a console's switches stay where they're put
static void flip(unsigned id, uint32_t bit, const char* name) {
	if (pressed(0, id)) {
		switches ^= bit;
		char text[64];
		snprintf(text, sizeof(text), "%s: %s", name, bit == 4 ? (switches & bit ? "B&W" : "colour") : switches & bit ? "A" : "B");
		message(text);
	}
}

// Bit numbers for the 2600 and 5200 consoles' own constants, kept here so this file needs only atr.h
enum {
	UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, FIRE = 16, FIRE_B = 32,
	A26_KEY = 1 << 8, A26_RESET = 1, A26_SELECT = 2, A26_BW = 4, A26_LEFT_PRO = 8, A26_RIGHT_PRO = 16,
	A52_KEY = 1 << 8, A52_START = 1 << 20, A52_PAUSE = 1 << 21, A52_RESET = 1 << 22,
	A78_RESET = 1, A78_SELECT = 2, A78_PAUSE = 4, A78_LEFT_A = 8, A78_RIGHT_A = 16,
	LYNX_OPTION_1 = 64, LYNX_OPTION_2 = 128, LYNX_PAUSE = 256,
	A8C_START = 1, A8C_SELECT = 2, A8C_OPTION = 4, A8C_RESET = 8, A8C_BREAK = 16,
	A8C_KEY_DOWN = 0x100, A8C_KEY_SHIFT = 0x40, A8C_KEY_CONTROL = 0x80,
};

static void read2600(struct AtrInput* in) {
	static const unsigned keys[2][12] = {
		{ RETROK_1, RETROK_2, RETROK_3, RETROK_q, RETROK_w, RETROK_e, RETROK_a, RETROK_s, RETROK_d, RETROK_z, RETROK_x, RETROK_c },
		{ RETROK_8, RETROK_9, RETROK_0, RETROK_i, RETROK_o, RETROK_p, RETROK_k, RETROK_l, RETROK_SEMICOLON, RETROK_COMMA, RETROK_PERIOD, RETROK_SLASH },
	};
	// Players go to the ports in order; a paddle pair takes two of them
	unsigned player = 0;
	for (int port = 0; port < 2; port++) {
		enum AtrDevice d = core->device ? core->device(console, port) : ATR_JOYSTICK;
		struct AtrPort* p = &in->port[port];
		if (d == ATR_PADDLES) {
			for (int i = 0; i < 2 && player < 4; i++, player++) {
				// Right turns the paddle clockwise. The stick and D-pad turn it while held (a game uses
				// only part of the knob's turn, so a stick standing for the whole turn would leave
				// most of its throw doing nothing), and the mouse turns it as far as it moves.
				int stickX = axis(player, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
				int x;
				if (optionIs(environ_cb, "arq_atr_paddle", "absolute")) {
					x = stickX;
				} else {
					int turn = stickX > -4096 && stickX < 4096 ? 0 : stickX / 48;
					turn += button(player, RETRO_DEVICE_ID_JOYPAD_RIGHT) ? 512 : 0;
					turn -= button(player, RETRO_DEVICE_ID_JOYPAD_LEFT) ? 512 : 0;
					turn += player == 0 && oskTakesPad() ? 0 : input_state_cb(player, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X) * 128;
					x = paddle[player] + turn;
					x = x < -32768 ? -32768 : x > 32767 ? 32767 : x;
					paddle[player] = x;
				}
				p->buttons |= !(player == 0 && oskTakesPad()) && input_state_cb(player, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) ? (i ? FIRE_B : FIRE) : 0;
				if (i) {
					p->y = x;
				} else {
					p->x = x;
				}
				p->buttons |= button(player, RETRO_DEVICE_ID_JOYPAD_B) || button(player, RETRO_DEVICE_ID_JOYPAD_A)
					? (i ? FIRE_B : FIRE) : 0;
			}
			continue;
		}
		if (player >= 4) {
			continue;
		}
		p->buttons = stick(player, UP, DOWN, LEFT, RIGHT) | (button(player, RETRO_DEVICE_ID_JOYPAD_B) ? FIRE : 0)
			| (button(player, RETRO_DEVICE_ID_JOYPAD_A) ? (d == ATR_GENESIS ? FIRE_B : FIRE) : 0);
		p->x = d == ATR_DRIVING ? axis(player, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) : 0;
		if (d == ATR_KEYPAD) {
			p->buttons |= (keypad(keys[port]) | oskKeys[port ? OSK_RIGHT_PAD : OSK_LEFT_PAD]) * A26_KEY;
		}
		player++;
	}
	flip(RETRO_DEVICE_ID_JOYPAD_L, A26_LEFT_PRO, "Left difficulty");
	flip(RETRO_DEVICE_ID_JOYPAD_R, A26_RIGHT_PRO, "Right difficulty");
	flip(RETRO_DEVICE_ID_JOYPAD_L2, A26_BW, "TV type");
	in->console = switches | (button(0, RETRO_DEVICE_ID_JOYPAD_START) || key(RETROK_F2) ? A26_RESET : 0)
		| (button(0, RETRO_DEVICE_ID_JOYPAD_SELECT) || key(RETROK_F1) ? A26_SELECT : 0);
}

static void read5200(struct AtrInput* in) {
	static const unsigned keys[12] = { RETROK_1, RETROK_2, RETROK_3, RETROK_4, RETROK_5, RETROK_6, RETROK_7, RETROK_8,
		RETROK_9, RETROK_MINUS, RETROK_0, RETROK_EQUALS };
	for (unsigned port = 0; port < 4; port++) {
		struct AtrPort* p = &in->port[port];
		p->buttons = stick(port, UP, DOWN, LEFT, RIGHT) | (button(port, RETRO_DEVICE_ID_JOYPAD_B) ? FIRE : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_A) ? FIRE_B : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_START) ? A52_START : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_SELECT) ? A52_PAUSE : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_R3) ? A52_RESET : 0);
		// The keypad's keys in their order: 1 2 3 4 5 6 7 8 9 * 0 #
		uint32_t k = (button(port, RETRO_DEVICE_ID_JOYPAD_L) ? 1 << 0 : 0) | (button(port, RETRO_DEVICE_ID_JOYPAD_R) ? 1 << 1 : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_L2) ? 1 << 2 : 0) | (button(port, RETRO_DEVICE_ID_JOYPAD_X) ? 1 << 9 : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_R2) ? 1 << 10 : 0) | (button(port, RETRO_DEVICE_ID_JOYPAD_Y) ? 1 << 11 : 0);
		if (port == 0) {
			// (The on-screen keypad's bits 12 to 14 are Start, Pause and Reset, as the console's follow its keys)
			k |= keypad(keys) | oskKeys[OSK_LEFT_PAD];
			p->buttons |= key(RETROK_F4) ? A52_START : 0;
			p->buttons |= key(RETROK_F3) ? A52_PAUSE : 0;
		}
		p->buttons |= k * A52_KEY;
		p->x = axis(port, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
		p->y = axis(port, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
	}
}

static void read7800(struct AtrInput* in) {
	for (unsigned port = 0; port < 2; port++) {
		in->port[port].buttons = stick(port, UP, DOWN, LEFT, RIGHT) | (button(port, RETRO_DEVICE_ID_JOYPAD_B) ? FIRE : 0)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_A) ? FIRE_B : 0);
	}
	flip(RETRO_DEVICE_ID_JOYPAD_L, A78_LEFT_A, "Left difficulty");
	flip(RETRO_DEVICE_ID_JOYPAD_R, A78_RIGHT_A, "Right difficulty");
	in->console = switches | (button(0, RETRO_DEVICE_ID_JOYPAD_START) ? A78_RESET : 0)
		| (button(0, RETRO_DEVICE_ID_JOYPAD_SELECT) ? A78_SELECT : 0) | (button(0, RETRO_DEVICE_ID_JOYPAD_X) ? A78_PAUSE : 0);
}

// The Atari's keyboard codes (POKEY's KBCODE, before shift and control) for the host's keys
static const struct {
	unsigned key;
	uint8_t code;
} atariKeys[] = {
	{ RETROK_a, 0x3F }, { RETROK_b, 0x15 }, { RETROK_c, 0x12 }, { RETROK_d, 0x3A }, { RETROK_e, 0x2A },
	{ RETROK_f, 0x38 }, { RETROK_g, 0x3D }, { RETROK_h, 0x39 }, { RETROK_i, 0x0D }, { RETROK_j, 0x01 },
	{ RETROK_k, 0x05 }, { RETROK_l, 0x00 }, { RETROK_m, 0x25 }, { RETROK_n, 0x23 }, { RETROK_o, 0x08 },
	{ RETROK_p, 0x0A }, { RETROK_q, 0x2F }, { RETROK_r, 0x28 }, { RETROK_s, 0x3E }, { RETROK_t, 0x2D },
	{ RETROK_u, 0x0B }, { RETROK_v, 0x10 }, { RETROK_w, 0x2E }, { RETROK_x, 0x16 }, { RETROK_y, 0x2B },
	{ RETROK_z, 0x17 }, { RETROK_1, 0x1F }, { RETROK_2, 0x1E }, { RETROK_3, 0x1A }, { RETROK_4, 0x18 },
	{ RETROK_5, 0x1D }, { RETROK_6, 0x1B }, { RETROK_7, 0x33 }, { RETROK_8, 0x35 }, { RETROK_9, 0x30 },
	{ RETROK_0, 0x32 }, { RETROK_RETURN, 0x0C }, { RETROK_SPACE, 0x21 }, { RETROK_BACKSPACE, 0x34 },
	{ RETROK_ESCAPE, 0x1C }, { RETROK_TAB, 0x2C }, { RETROK_MINUS, 0x0E }, { RETROK_EQUALS, 0x0F },
	{ RETROK_SEMICOLON, 0x02 }, { RETROK_COMMA, 0x20 }, { RETROK_PERIOD, 0x22 }, { RETROK_SLASH, 0x26 },
	{ RETROK_LEFTBRACKET, 0x36 }, { RETROK_RIGHTBRACKET, 0x37 }, { RETROK_QUOTE, 0x06 }, { RETROK_BACKSLASH, 0x07 },
	{ RETROK_CAPSLOCK, 0x3C }, { RETROK_BACKQUOTE, 0x27 }, { RETROK_F1, 0x11 },
	// The arrow keys are control with - = + *
	{ RETROK_UP, 0x8E }, { RETROK_DOWN, 0x8F }, { RETROK_LEFT, 0x86 }, { RETROK_RIGHT, 0x87 },
};

// The 8-bit computers: four joysticks on the RetroPads, the console keys (Start, Select, Option on
// the pad and on F4, F3, F2; Reset on F5 and L2; Break on F7) and the keyboard
static void read800(struct AtrInput* in) {
	for (unsigned port = 0; port < 4; port++) {
		in->port[port].buttons = stick(port, UP, DOWN, LEFT, RIGHT)
			| (button(port, RETRO_DEVICE_ID_JOYPAD_B) || button(port, RETRO_DEVICE_ID_JOYPAD_A) ? FIRE : 0);
		// A paddle's knob, for every game: one in BASIC may read it unnoticed
		in->port[port].x = axis(port, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	}
	in->console = (button(0, RETRO_DEVICE_ID_JOYPAD_START) || key(RETROK_F4) ? A8C_START : 0)
		| (button(0, RETRO_DEVICE_ID_JOYPAD_SELECT) || key(RETROK_F3) ? A8C_SELECT : 0)
		| (button(0, RETRO_DEVICE_ID_JOYPAD_X) || key(RETROK_F2) ? A8C_OPTION : 0)
		| (button(0, RETRO_DEVICE_ID_JOYPAD_L2) || key(RETROK_F5) ? A8C_RESET : 0)
		| (key(RETROK_F7) || key(RETROK_PAUSE) ? A8C_BREAK : 0) | oskKeys[OSK_CONSOLE];
	uint16_t code = 0;
	for (size_t i = 0; i < sizeof(atariKeys) / sizeof(atariKeys[0]) && !code; i++) {
		if (key(atariKeys[i].key)) {
			code = A8C_KEY_DOWN | atariKeys[i].code;
		}
	}
	code = code ? code : oskCode;
	// The pad's Y is the space bar and R Return, for games that ask for them
	if (!code && button(0, RETRO_DEVICE_ID_JOYPAD_Y)) {
		code = A8C_KEY_DOWN | 0x21;
	}
	if (!code && button(0, RETRO_DEVICE_ID_JOYPAD_R)) {
		code = A8C_KEY_DOWN | 0x0C;
	}
	if (code) {
		code |= key(RETROK_LSHIFT) || key(RETROK_RSHIFT) || oskKeys[OSK_SHIFT] ? A8C_KEY_SHIFT : 0;
		code |= key(RETROK_LCTRL) || key(RETROK_RCTRL) || oskKeys[OSK_CONTROL] ? A8C_KEY_CONTROL : 0;
	}
	in->key = code;
}

// Port 1 is a second Lynx's, when two are linked
static void readLynx(struct AtrInput* in) {
	for (int p = 0; p < 2; p++) {
		in->port[p].buttons = stick(p, UP, DOWN, LEFT, RIGHT) | (button(p, RETRO_DEVICE_ID_JOYPAD_A) ? FIRE : 0)
			| (button(p, RETRO_DEVICE_ID_JOYPAD_B) ? FIRE_B : 0) | (button(p, RETRO_DEVICE_ID_JOYPAD_L) ? LYNX_OPTION_1 : 0)
			| (button(p, RETRO_DEVICE_ID_JOYPAD_R) ? LYNX_OPTION_2 : 0) | (button(p, RETRO_DEVICE_ID_JOYPAD_START) ? LYNX_PAUSE : 0);
	}
}

void retro_run(void) {
	bool updated = false;
	if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated) {
		optionsForget();
	}
	atrMode = optionIs(environ_cb, "arq_atr_mode", "Exact") ? ATR_EXACT
		: optionIs(environ_cb, "arq_atr_mode", "Balanced") ? ATR_BALANCED : ATR_FAST;
	input_poll_cb();
	// Looked at each frame: an option, a device plugged in or a loaded state may change it
	enum StickUse use[4];
	findStickUse(use);
	bool const hadOsk = oskHas();
	useOsk();
	if (memcmp(use, stickUse, sizeof(use)) || oskHas() != hadOsk) {
		memcpy(stickUse, use, sizeof(use));
		describeInput();
	}
	memset(oskKeys, 0, sizeof(oskKeys));
	oskCode = 0;
	if (oskHas()) {
		oskUpdate(oskButtons(input_state_cb, 0, input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3) != 0));
		oskForEachDown(pressOsk);
	}
	struct AtrInput in;
	memset(&in, 0, sizeof(in));
	for (int p = 0; p < 4; p++) {
		in.port[p].gunX = in.port[p].gunY = -1;
	}
	switch (core->system) {
	case ATR_2600: read2600(&in); break;
	case ATR_5200: read5200(&in); break;
	case ATR_800: read800(&in); break;
	case ATR_7800: read7800(&in); break;
	default: readLynx(&in); break;
	}
	applyCheats();
	core->run(console, &in);
	const char* notice = core->notice ? core->notice(console) : NULL;
	if (notice) {
		message(notice);
	}

	// A 2600 game settles its frame rate and height after a few frames, and a Lynx game sets its own
	struct AtrVideo v;
	currentVideo(&v);
	double fps = core->fps(console);
	if (fps != newFps) {
		newFps = fps;
		newFpsFrames = 0;
	}
	if (fps != lastFps && ++newFpsFrames >= RATE_HOLD) {
		struct retro_system_av_info av;
		retro_get_system_av_info(&av);
		environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av);
	} else if (v.width != lastWidth || v.height != lastHeight || v.aspect != lastAspect) {
		struct retro_game_geometry g;
		geometry(&g, &v);
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
		lastWidth = v.width;
		lastHeight = v.height;
		lastAspect = v.aspect;
	}
	if (oskOpen() && v.width <= PICTURE_WIDTH && v.height <= PICTURE_HEIGHT) {
		// On a copy, as the console keeps its picture from frame to frame
		static uint32_t picture[PICTURE_WIDTH * PICTURE_HEIGHT];
		for (int y = 0; y < v.height; y++) {
			memcpy(picture + y * v.width, v.pixels + y * v.pitch, (size_t) v.width * sizeof(uint32_t));
		}
		oskDraw32(picture, (unsigned) v.width, (unsigned) v.width, (unsigned) v.height);
		video_cb(picture, v.width, v.height, (size_t) v.width * sizeof(uint32_t));
	} else {
		video_cb(v.pixels, v.width, v.height, (size_t) v.pitch * sizeof(uint32_t));
	}

	int16_t samples[2048 * 2];
	int count;
	while ((count = core->audio(console, samples, 2048)) > 0) {
		audio_batch_cb(samples, count);
	}
}

// The on-screen keyboard's state follows the console's, for the consoles that can have one
static size_t oskStateSize(void) {
	return core->system == ATR_2600 || core->system == ATR_5200 || core->system == ATR_800 ? OSK_STATE_SIZE : 0;
}

size_t retro_serialize_size(void) {
	return console && core->stateSize ? core->stateSize(console) + oskStateSize() : 0;
}

bool retro_serialize(void* data, size_t size) {
	if (!console || !core->stateSave || size < retro_serialize_size() || !core->stateSave(console, data)) {
		return false;
	}
	if (oskStateSize()) {
		oskSave((uint8_t*) data + core->stateSize(console));
	}
	return true;
}

bool retro_unserialize(const void* data, size_t size) {
	if (!console || !core->stateLoad) {
		return false;
	}
	// 1.5 and earlier had no on-screen keyboard: their states end with the console's
	size_t const osk = oskStateSize();
	const uint8_t* const tail = osk && size > osk ? (const uint8_t*) data + size - osk : NULL;
	bool const has = tail && !memcmp(tail, "OSK", 3);
	if (!core->stateLoad(console, data, has ? size - osk : size)) {
		return false;
	}
	// (The state says what is plugged in)
	useOsk();
	oskLoad(has ? tail : NULL, has ? osk : 0);
	return true;
}

void retro_cheat_reset(void) {
	cheatCount = 0;
}

void retro_cheat_set(unsigned index, bool enabled, const char* code) {
	if (enabled && code && console) {
		addCheats(code);
	}
}

static uint8_t* memoryFor(unsigned id, size_t* size) {
	*size = 0;
	if (!console || !core->memory) {
		return NULL;
	}
	if (id == RETRO_MEMORY_SAVE_RAM) {
		return core->memory(console, ATR_MEMORY_SAVE, size);
	}
	if (id == RETRO_MEMORY_SYSTEM_RAM) {
		return core->memory(console, ATR_MEMORY_RAM, size);
	}
	return NULL;
}

void* retro_get_memory_data(unsigned id) {
	size_t size;
	return memoryFor(id, &size);
}

size_t retro_get_memory_size(unsigned id) {
	size_t size;
	memoryFor(id, &size);
	return size;
}
