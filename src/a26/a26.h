/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_A26_H
#define ARQ_ATR_A26_H

#include "atr.h"
#include "common/blip.h"
#include "common/riot.h"
#include "common/savekey.h"
#include "common/tiasound.h"
#include "cpu/m6502.h"

// The Atari 2600: a 6507, the TIA and a RIOT. The CPU runs a cycle at a time, and the TIA three
// colour clocks for each, so every register write lands on the clock it would on the console.

// AtrPort.buttons for a joystick; a paddle pair reads x and y (32767 fully clockwise, the least
// resistance, where games put their bat at the right) and the two
// fire buttons A26_FIRE and A26_FIRE_B; a keypad has its twelve keys from A26_KEY up (1 2 3, 4 5 6,
// 7 8 9, * 0 #)
enum {
	A26_UP = 1, A26_DOWN = 2, A26_LEFT = 4, A26_RIGHT = 8, A26_FIRE = 16, A26_FIRE_B = 32, A26_FIRE_C = 64,
	A26_KEY = 1 << 8
};
// AtrInput.console
enum {
	A26_RESET = 1, A26_SELECT = 2, A26_BW = 4, A26_LEFT_PRO = 8, A26_RIGHT_PRO = 16
};

enum { TIA_LINE = 228, TIA_HBLANK = 68, TIA_WIDTH = 160, A26_MAX_LINES = 400 };

enum A26Controller { A26_JOYSTICK, A26_PADDLES, A26_KEYPAD, A26_DRIVING, A26_GENESIS };

// A player, missile or ball: a counter around the 160 visible clocks that starts a copy of the
// object where NUSIZ's decodes say, and the copy being drawn
struct TiaObject {
	uint8_t counter;
	bool rendering;
	// Clocks since the copy's start was decoded, from a negative latency; pixels come out from 0
	int8_t render;
	uint8_t sample, copy;
	// Players: clocks per pixel, the size NUSIZ last asked for and when it takes over
	uint8_t divider, dividerPending, trip;
	int8_t dividerChange;
	// Missiles and ball: the width, and the width a clock during HMOVE's ripple leaves
	uint8_t width, effectiveWidth;
	uint8_t decodes;
	// HMOVE: the extra clocks wanted, and whether they are still coming
	uint8_t hmClocks;
	bool moving;
	// The object's output on the clock just run
	bool on;
	uint8_t lastMove;
};

struct Tia {
	// The horizontal counter (0-227), its shift after RSYNC, and the line of the frame
	int hctr, hctrDelta, line;
	bool hblank, extendedHblank;
	bool movement;
	uint8_t movementClock;
	struct TiaObject p[2], m[2], bl;
	// Players' graphics: new and old (VDEL) copies, and the pattern in drawing order
	uint8_t grpNew[2], grpOld[2], pattern[2];
	bool vdel[2], reflect[2];
	bool enam[2], resmp[2];
	bool enablNew, enablOld, vdelBl;
	uint32_t pf;
	uint8_t pf0, pf1, pf2;
	bool pfReflect, pfReflectLatched, pfOn, score, pfPriority;
	uint8_t colup[2], colupf, colubk;
	uint16_t collisions;
	bool vsync, vblank, dump, latch;
	uint8_t vsyncLines;
	// Writes waiting their few clocks to take effect
	struct {
		uint8_t reg, value;
		int8_t delay;
	} queue[16];
	int queued;
	// INPT4 and INPT5 latches, and when each paddle capacitor began charging
	bool latched[2];
	uint64_t chargeStart;
	uint64_t clock;
	struct TiaSound sound;
	int soundLevel;
	uint32_t frameClock;
};

struct A26Cart {
	const uint8_t* rom;
	uint32_t size;
	int scheme;
	// The ROM offset mapped at each 1K of $1000-$1FFF
	uint32_t slice[4];
	uint16_t bank;
	bool superchip, ramOn;
	// A start bank the game is known to need, plus one (0 for the board's own)
	uint8_t startBank;
	uint8_t ramPage;
	// FE: the access after one to $01FE picks the bank
	bool feArmed;
	uint8_t ram[2048];
	// DPC: data fetchers, the random number generator and the music clock
	uint8_t dpcTop[8], dpcBottom[8], dpcFlag[8];
	uint16_t dpcCounter[8];
	uint8_t dpcRandom;
	bool dpcMusic[8];
	uint32_t dpcClock;
	// Supercharger: its 6K of RAM in three banks, the ROM, and the load being read
	uint8_t arRam[3][2048];
	uint8_t arRom[2048];
	uint8_t arControl, arData;
	uint8_t arPending;
	uint32_t arTransitions;
	uint16_t arLastAddress;
	bool arWriteEnable, arPower;
	uint8_t arLoad;
	// The Harmony's RAM, for DPC+ and CDF: the driver's 2K or 3K, then the display data
	uint8_t harmonyRam[32768];
	// DPC+: its 8K of RAM (the driver's, then 4K of display data and the frequency table), the
	// fractional fetchers, the random numbers, the three music voices, CALLFUNCTION's parameters
	// and fast fetch
	uint32_t dpcpFrac[8];
	uint8_t dpcpFracInc[8];
	uint32_t dpcpRandom;
	uint32_t dpcpMusic[3], dpcpNote[3];
	uint8_t dpcpWave[3];
	uint8_t dpcpParam[8], dpcpParamCount;
	bool dpcpFastFetch, dpcpLdaImmediate;
	uint32_t dpcpCycles, dpcpOsc;
	// CDF: which kind, where its driver keeps the data streams, the mode, the JMP and LDA #
	// operands it is answering for, and the three music voices
	uint8_t cdfKind, cdfAmplitude, cdfJumpMask;
	uint16_t cdfStreams, cdfIncrements, cdfWaves, cdfFetcherOffset;
	bool cdfLdx, cdfLdy;
	uint8_t cdfMode, cdfJumps, cdfJumpStream;
	uint16_t cdfJumpOperand, cdfFetchOperand;
	uint32_t cdfFetchArmed;
	uint32_t cdfMusic[3], cdfNote[3];
	uint8_t cdfWaveSize[3];
	// The CPU's cycles (WSYNC holds included), and the music's clock last caught up to them
	uint32_t cdfCycles, cdfAudioAt, cdfOsc;
};

struct A26 {
	struct M6502 cpu;
	struct Riot riot;
	struct Tia tia;
	struct A26Cart cart;
	uint8_t bus;
	uint16_t lastAddress;
	bool lastWrite, wsync;
	// CPU cycles the TIA hasn't run yet (in what was padding; none outside a frame)
	uint16_t tiaOwed;
	struct AtrInput input;
	enum A26Controller controller[2];
	// What the game wants plugged in, by its code, its facts and the options
	enum A26Controller wanted[2];
	bool swapPorts, swapPaddles;
	// The console switches a game is known to want (added to the player's)
	uint32_t knownSwitches;
	bool knownPal;
	// The driving controllers' positions, in quarter turns of their wheel's code
	int32_t wheel[2];
	// A SaveKey (or AtariVox) in the right port, for games whose code talks to one
	bool saveKey;
	struct SaveKey key;
	bool pal, palColors;
	// The frame being drawn as colour numbers
	uint8_t lines[A26_MAX_LINES][TIA_WIDTH];
	uint32_t palette[256];
	int frameLines, lastLines, firstLine, height;
	int detect, detectPal;
	bool frameDone;
	uint64_t frames;
	struct Blip blip;
	uint8_t* romCopy;
	// Not saved (states end before here): the colour numbers each row of pixels was last made from
	bool rowKept[A26_MAX_LINES];
	uint8_t rowColours[A26_MAX_LINES][TIA_WIDTH];
	// The last whole frame as pixels, which each frame makes again
	uint32_t pixels[A26_MAX_LINES * TIA_WIDTH];
	// The "2600 palette" option: whose colours the picture is shown in (0 worked out, 1 Stella's, 2 z26's),
	// and those colours by number. A state holds palette, the same whatever is picked
	uint8_t colourSet;
	uint32_t shown[256];
	// The recompiler (Balanced and Fast): its clock and how far the machine has run, in CPU cycles,
	// the mirrors of the cartridge it has mapped (one per 8K) and the banks they were mapped with
	struct Jit* jit;
	uint64_t ticks, done;
	bool jitOpen;
	uint8_t jitMirrors;
	uint32_t jitSlice[4];
	bool jitRamOn;
	uint8_t jitRamPage;
	// Going in and out of compiled code costs more than it saves in a game that runs much on the
	// interpreter anyway: the frames left on the interpreter, and this frame's instructions there
	uint8_t jitRest;
	uint32_t jitSlow;
	// The Supercharger's control register the mirrors were mapped with
	uint8_t jitControl;
	// Bus accesses, and the DPC's music: the accesses its clock has counted, and where the TIA's
	// catching up started (its first access and clock) or that it is in a WSYNC hold
	uint32_t accesses, dpcApplied, dpcBase, dpcClockStart;
	bool dpcHold;
	// A WSYNC hold compiled code ran ended the frame: the next instruction is still this frame's
	bool jitOneMore;
	// The 64-byte chunks of the 64K code is compiled from, and whether banks may have changed since
	// the mirrors were last mapped (the interpreter ran outside them)
	uint8_t jitCode[128];
	bool jitStale;
};

// tia.c
void tiaReset(struct A26* a);
void tiaLoaded(struct Tia* t);
void tiaClocks(struct A26* a, int clocks);
uint8_t tiaRead(struct A26* a, uint16_t address);
void tiaWrite(struct A26* a, uint16_t address, uint8_t value);

// controllers.c: the controller a game's code reads from a port (0 left, 1 right)
enum A26Controller a26DetectController(const uint8_t* rom, size_t size, int port);
bool a26DetectSaveKey(const uint8_t* rom, size_t size);

// cart.c
// The board whose music the TIA samples
enum { A26_SCHEME_DPC = 19, A26_SCHEME_DPCP = 24, A26_SCHEME_CDF = 25 };
bool a26CartLoad(struct A26* a, const uint8_t* rom, size_t size, const char* name, char* error, size_t errorSize);
// The memory of the board's that a state leaves out, the cartridge `at` bytes into the console
int a26CartStateHoles(const struct A26Cart* c, size_t at, struct StateHole holes[2]);
// A board from a save state: false if it is another game's
bool a26CartLoaded(struct A26Cart* c, const struct A26Cart* live);
void a26CartReset(struct A26* a);
// Every bus access passes the cartridge; a read gives ROM or RAM when the cartridge answers
// (*driven) and a write may be the data or a bankswitch
uint8_t a26CartRead(struct A26* a, uint16_t address, bool* driven);
void a26CartWrite(struct A26* a, uint16_t address, uint8_t value);
// Called for accesses below $1000 too: some boards watch the whole bus
void a26CartWatch(struct A26* a, uint16_t address, uint8_t value);
// The recompiler's view (Balanced and Fast): whether it can run the board, and where the 64 bytes at
// a cartridge address (a multiple of 64 below $1000) can be read straight from: memory code may be
// compiled from (*rom set), a RAM's read port, or NULL
bool a26CartJitOk(const struct A26* a);
const uint8_t* a26CartChunk(const struct A26* a, uint16_t at, bool* rom);
// Whether the board watches accesses to an address in the RIOT's RAM
bool a26CartSeesRam(const struct A26* a, uint16_t address);
// The Supercharger wrote its RAM: the byte at host, at a cartridge address (below $1000)
void a26JitWrote(struct A26* a, uint16_t at, const uint8_t* host);
// Whether the board waits on the very next access (the interpreter then runs until it doesn't)
bool a26CartWaits(const struct A26* a);
// The DPC's music clock, which counts bus accesses, caught up to the one numbered to (a->accesses)
void a26CartSync(struct A26* a, uint32_t to);
const char* a26CartName(const struct A26* a);
// Starts a game that needs no reset vector (a Supercharger load); false for any other
bool a26CartStart(struct A26* a);
// A board's own sound, 0-15, at a TIA clock of the frame
int a26CartSound(struct A26* a, uint32_t frameClock);

#endif
