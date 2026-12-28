/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_ATR_H
#define ARQ_ATR_ATR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// What every console here gives its frontend (the libretro core, the headless runner, the tests):
// a game goes in, and each run() makes one frame of picture and sound from the controllers' state.

enum AtrSystem { ATR_2600, ATR_5200, ATR_7800, ATR_LYNX, ATR_800, ATR_SYSTEMS };

enum AtrRegion { ATR_REGION_AUTO, ATR_REGION_NTSC, ATR_REGION_PAL, ATR_REGION_SECAM };

struct AtrGame {
	const uint8_t* data;
	size_t size;
	// The file's name without its folder, for formats told apart by extension; may be NULL
	const char* name;
	// The console's BIOS or boot ROM, or NULL to run without (each console says what it does then)
	const uint8_t* bios;
	size_t biosSize;
	// A second ROM some consoles take: the 8-bit computers' BASIC
	const uint8_t* bios2;
	size_t bios2Size;
	// A disk for the 8-bit computers' drive 1 beside a program file: the disk it was loaded from,
	// which answers once the program has started (the boot doesn't see it). May be NULL.
	const uint8_t* disk;
	size_t diskSize;
	enum AtrRegion region;
	// An option's value by name, or NULL for its default. May itself be NULL.
	const char* (*option)(const char* key);
};

// One controller port. Each console's header says which bits and axes it reads.
struct AtrPort {
	uint32_t buttons;
	// A stick, paddle pair, trackball movement or driving wheel: -32768 to 32767
	int16_t x, y;
	// A light gun's aim in screen pixels, -1 off screen
	int16_t gunX, gunY;
};

struct AtrInput {
	struct AtrPort port[4];
	// The console's own switches (reset, select, pause, difficulty, ...)
	uint32_t console;
	// A computer's keyboard: the key that is down, in the console's own code (0 for none)
	uint16_t key;
};

struct AtrVideo {
	// 0x00RRGGBB, pitch pixels from one line to the next
	const uint32_t* pixels;
	int width, height, pitch;
	// Width over height of the picture as displayed
	double aspect;
};

// The console's RAM, the cartridge's save memory (EEPROM), and RAM on the cartridge (the 7800's
// at $4000)
enum AtrMemory { ATR_MEMORY_RAM, ATR_MEMORY_SAVE, ATR_MEMORY_CART_RAM };

// What is plugged into a controller port (AtrInput.port's numbering), so a frontend knows how to
// fill it: a paddle pair takes two players on one port, x and y
enum AtrDevice { ATR_JOYSTICK, ATR_PADDLES, ATR_KEYPAD, ATR_DRIVING, ATR_GENESIS };

enum { ATR_SAMPLE_RATE = 48000 };

struct AtrCore {
	enum AtrSystem system;
	const char* name;
	// A console with the game in it and powered on, or NULL with the reason in error
	void* (*create)(const struct AtrGame* game, char* error, size_t errorSize);
	void (*destroy)(void* console);
	// The reset button, or with power the power switch
	void (*reset)(void* console, bool power);
	// Runs one frame
	void (*run)(void* console, const struct AtrInput* input);
	// The frame run() finished
	void (*video)(void* console, struct AtrVideo* video);
	// Takes up to max stereo frames (two int16 each) of what run() played, at ATR_SAMPLE_RATE
	int (*audio)(void* console, int16_t* samples, int max);
	double (*fps)(void* console);
	// Save states: a fixed size per game, and a state loads only into the same game
	size_t (*stateSize)(void* console);
	bool (*stateSave)(void* console, uint8_t* data);
	bool (*stateLoad)(void* console, const uint8_t* data, size_t size);
	// The console's RAM (for cheats and achievements) or the cartridge's save memory; NULL if none
	uint8_t* (*memory)(void* console, enum AtrMemory which, size_t* size);
	// What the game has plugged into a port; NULL when every port is the console's own controller
	enum AtrDevice (*device)(void* console, int port);
	// Plugs a controller into a port, or with -1 the one the game wants; NULL when a console has
	// only its own
	void (*plug)(void* console, int port, int device);
	// The 8-bit computers' drive 1: the game's disk (0), the save disk (1) or none (-1) put in it.
	// Returns whether the game came on a disk; NULL for consoles without one
	bool (*insertDisk)(void* console, int which);
	// Puts another image in the place of the game's disk; false, and nothing changed, when it isn't one
	bool (*loadDisk)(void* console, const uint8_t* data, size_t size);
	// A message for the player, once (NULL: none now)
	const char* (*notice)(void* console);
};

extern const struct AtrCore a26Core, a52Core, a78Core, lynxCore, a8Core;

// How closely the consoles are followed: Exact clock for clock; Balanced with timing a frame or so
// out at most; Fast with differences too small to see or hear. Set between frames; it isn't
// part of a saved state, so a state loads in any mode.
enum AtrMode { ATR_EXACT, ATR_BALANCED, ATR_FAST };
extern enum AtrMode atrMode;

// The console for a file, by its extension and then by what is in it; NULL if none takes it
const struct AtrCore* atrCoreFor(const uint8_t* data, size_t size, const char* name);

#endif
