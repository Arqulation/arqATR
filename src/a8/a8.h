/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_A8_H
#define ARQ_ATR_A8_H

#include "atr.h"
#include "common/blip.h"
#include "common/pokey.h"
#include "cpu/m6502.h"

// Atari's 6502 machines with ANTIC, GTIA and POKEY: the 5200 and the 400/800/XL/XE computers. One
// machine with two cores: the 5200 has its keypad controllers, 2K BIOS and cartridge; the computers
// add the PIA (joysticks, memory banking, the serial bus's command line), the keyboard and console
// keys, the OS ROM and BASIC, and the serial bus's disk drives.

// AtrPort.buttons on the 5200: the stick as a D-pad (or x and y for the real thing), the two fire
// buttons, the keypad's twelve keys from A52_KEY (1 2 3 4 5 6 7 8 9 * 0 #), then Start, Pause and
// Reset. On the computers a port is a joystick: the directions and A52_FIRE.
enum {
	A52_UP = 1, A52_DOWN = 2, A52_LEFT = 4, A52_RIGHT = 8, A52_FIRE = 16, A52_FIRE_TOP = 32, A52_KEY = 1 << 8,
	A52_START = 1 << 20, A52_PAUSE = 1 << 21, A52_RESET = 1 << 22
};

// AtrInput.console on the computers: the console keys, Reset, Break and the Help key, and
// AtrInput.key the key that is down (A8_KEY_DOWN | POKEY's code, with its shift and control bits)
enum { A8_START = 1, A8_SELECT = 2, A8_OPTION = 4, A8_RESET = 8, A8_BREAK = 16 };
enum { A8_KEY_DOWN = 0x100, A8_KEY_SHIFT = 0x40, A8_KEY_CONTROL = 0x80 };

enum { A8_WIDTH = 384, A8_HEIGHT = 240, A8_FIRST_LINE = 8, A8_DMA_LINES = 16 };

// A scan line's playfield, as ANTIC makes it: for each colour clock the colour register it shows
// (COLBK for none) and, for the one-bit high resolution modes, the two half-clock pixels
struct Playfield {
	uint8_t reg[228];
	uint8_t hires[228];
	bool hiresLine;
	// The GTIA modes: a four-bit value every two colour clocks
	uint8_t value[228];
};

struct Antic {
	uint8_t dmactl, chactl, chbase, pmbase, hscrol, vscrol, nmien, nmist;
	uint16_t dlist, scan;
	// The row being shown: its instruction, the scan line within it and its last, and its bytes
	uint8_t instruction, rowLine, rowLast;
	bool rowDli, vscrolling, waitVblank;
	// The row ends where VSCROL says (the one after a scrolling region)
	bool rowStopVscroll;
	// Its bytes: a ring of 63 when the playfield's DMA runs on past its stop, the last 15 of
	// which read as $FF
	uint8_t row[64];
	uint8_t rowBytes;
	int line;
	// The instruction when the vertical blank began: it is taken up again at the frame's first line
	uint8_t prevInstruction;
};

struct Gtia {
	uint8_t hposp[4], hposm[4], sizep[4], sizem, grafp[4], grafm, color[9], prior, vdelay, gractl, consol;
	// Collisions: missiles and players against the playfields and against players
	uint8_t mpf[4], ppf[4], mpl[4], ppl[4];
	// Players 0-3 and missiles 0-3: their shift registers and where each is in its size's count
	uint8_t shift[8], shiftState[8];
};

// The computers' PIA: port A the joysticks' directions, port B the XL/XE's memory banks, and their
// control registers (PACTL's and PBCTL's CA2/CB2 lines are the cassette motor and the serial bus's
// command line)
struct Pia {
	uint8_t outA, ddrA, outB, ddrB, pactl, pbctl;
	// A CA2/CB2 transition waiting for an input mode to turn it into the IRQ flag (bit 6); CB2's
	// last level driven (0 floating, 1 high, 2 low)
	bool edgeA, edgeB;
	uint8_t cb2;
};

// The largest cartridge, disk or tape image taken: 16 MB
enum { A8_FILE_MOST = 0x1000000 };
// (A8_CART_SUPER is the 5200's only one: the others are the computers')
enum A8Cart { A8_CART_NONE, A8_CART_8K, A8_CART_16K, A8_CART_XEGS, A8_CART_XEGS_SWITCH, A8_CART_SIC, A8_CART_SUPER };

// A disk drive on the serial bus with its image: sectors of 128 or 256 bytes, the first three
// always 128; an ATX image also has each track's sectors where they are on the disk
struct A8Sector {
	uint32_t offset;
	uint16_t angle;
	uint8_t status;
	// Where the sector's weak (randomly read) bytes start, 0xFFFF for none
	uint16_t weak;
};

struct A8Disk {
	uint8_t* image;
	uint32_t size, dataOffset;
	uint16_t sectorSize, sectors;
	bool atx;
	// Write-protected (the game's own disk), and whether it is the save disk
	bool locked, save;
	// ATX: for each of 40 tracks, its sectors' numbers and where to find them
	struct A8Track {
		uint8_t count;
		uint8_t number[64];
		struct A8Sector sector[64];
	} track[40];
};

// The serial bus: the command frame being received, the device's reply being sent and when its
// next byte arrives
struct A8Sio {
	uint8_t frame[5];
	uint8_t frameCount;
	bool command;
	// The reply: bytes queued and when the next is due (a8Now's cycles)
	uint8_t reply[260];
	uint16_t replyCount, replySent;
	uint64_t nextByte;
	// When the last byte the computer sent has gone out of POKEY (it is handed over as it is
	// written, up to two bytes before)
	uint64_t sentBy;
	// The operation's time, between the acknowledgment and the result
	uint32_t operation;
	// A write's data frame still to come: how many bytes, and the sector it goes to
	uint16_t expect, writeSector;
	uint8_t writeData[260];
	uint16_t writeCount;
	uint8_t drive;
	// The drive's head and the last status
	uint8_t headTrack, driveStatus, fdcStatus;
	uint32_t weakSeed;
};

// The program recorder: the chunk the tape is at, the record playing and its byte, the bit time
struct A8Tape {
	uint32_t at, record, recordLength, byte, bitCycles;
	// When the playing byte started and when it ends (a8Now's cycles), and when the motor stopped
	uint64_t byteStart, next, stoppedAt;
	bool motor, started;
	// The byte coming in was cut off: POKEY's receiver was reset (SKCTL) partway through it
	bool dropped;
	// The motor is off but the tape coasts to the end of the byte it was playing
	bool coasting;
};

struct A8 {
	struct M6502 cpu;
	struct Antic antic;
	struct Gtia gtia;
	struct Pokey pokey;
	struct Pia pia;
	// The computers: 64K, and the 130XE's four 16K banks after it. The 5200 uses the first 16K.
	uint8_t ram[0x20000];
	uint8_t bios[0x800];
	uint8_t os[0x4000], basic[0x2000];
	bool computer, xl, xe, pal, basicOn, haveBasic;
	// The Reset and Break keys last frame, to act on a press
	bool resetHeld, breakHeld;
	int lines;
	// The 5200: what shows at each 4K from $4000 to $BFFF, as an offset into the cartridge
	uint32_t map[8];
	// The computers' cartridge: its kind, the bank at $8000 and whether it is switched off
	enum A8Cart cartKind;
	uint8_t cartBank;
	bool cartOff;
	uint8_t bus;
	// The line: its cycle, and which of its cycles ANTIC takes for its fetches (the CPU waits)
	int cycle;
	// Cycles to come that only count (a8.c: calmCycles)
	int calm;
	// Balanced: CPU cycles on plain memory not yet run on the machine (a8.c: runOwed)
	int owed;
	// and how many can be owed before they need running (a8.c: owedFit)
	int owedFit;
	// The next colour clock of the line the players' and missiles' shifters have to run
	int spriteClock;
	// PRIOR had a GTIA mode on at cycle 16 of this line (pseudo mode E)
	bool pseudoE;
	// Phantom P/M DMA on this line: 1 players from the bus at cycles 4-7, 2 at cycles 3-6
	uint8_t phantom;
	// The vertical blank followed a high resolution line: GTIA keeps going through it
	bool vblankBug;
	// Character data fetched past cycle 105 this line (from the bus), by character
	uint8_t virtByte[48];
	uint64_t virtMask;
	uint8_t dma[116];
	// The cycles ANTIC leaves the CPU, in order, and how many of them come at or before each cycle
	uint8_t freeCycle[116], freeUpTo[116];
	bool freeStale;
	// The map's parts: the fixed cycles 0-7, and the playfield's name and character fetches;
	// where its fetches start and stop, whether each is settled (the beam is past it), whether
	// they happen at all, whether this is the row's first line, and the row's address
	uint8_t dmaFixed[8], pfName[116], pfChar[116];
	// The last map dmaMap made, and what it was made from
	uint8_t dmaKeptMap[116], dmaKey[12];
	bool dmaKept;
	int pfStart, pfEnd;
	bool pfLatchStart, pfLatchEnd, pfActive, pfFirst;
	uint16_t pfRowAddr;
	// The DMA clock's stray bits, left when a line's DMA missed its stop: they fetch on through
	// the next lines (Altirra's abnormal DMA), in the text modes' timing; those a slower mode
	// takes up from the last line's end; whether this line runs on the clock, and its decode
	// pattern (nonzero when stray bits shape what it shows); the address the line's fetches
	// start from, the ring slot each name fetch fills, and what each character fetch past cycle
	// 105 took from the bus
	uint8_t pfClock, pfClockEnding;
	bool pfStray;
	uint8_t pfDecode;
	uint16_t pfLineAddr;
	uint8_t pfSlot[116], pfStrayBus[116];
	// Machine cycles from power on to the start of this frame (a8Now gives the cycle now)
	uint64_t frameStart;
	// The computers hold Option through start-up so the XL's BASIC stays off
	int holdOption;
	bool frameDone;
	// The interrupt this line raises at cycle 8 (NMIST's bit), or 0
	uint8_t nmiLine, nmiEarly;
	// When a WSYNC write's hold begins (machine time), or 0
	uint64_t wsyncAt;
	// The line being shown: its playfield once made, and how far along it is drawn (colour clock)
	struct Playfield pf;
	bool pfReady;
	int drawnClock;
	// GTIA's speaker (CONSOL bit 3), heard through the sound
	bool speaker;
	struct AtrInput input;
	uint32_t colors[256];
	struct Blip blip;
	int soundLevel;
	struct A8Sio sio;
	// Not in a save state: the cartridge and disk images
	uint8_t* rom;
	uint32_t romSize;
	// The 40K board, and where in the image its two banked windows start
	bool board40k;
	uint32_t base40k;
	// Where each page reads from, or NULL where a read needs looking at (a8.c: pages)
	const uint8_t* page[256];
	struct A8Disk disk[4];
	struct A8Tape tapeState;
	// A CAS image in the program recorder (not in a save state)
	uint8_t* tape;
	uint32_t tapeSize;
	// Booting a tape: Start held at power-on, then a key when the OS beeps for one
	int holdStart;
	// Keys typed for the player (a BASIC tape's CLOAD, then RUN once loaded): the text, how far
	// along it is, and the line that follows
	const char* typing;
	const char* typingNext;
	uint16_t typed, typeWait;
	uint8_t typeHeld;
	// An XEX program, loaded the way DOS would once the OS has started (not in a save state)
	uint8_t* xex;
	uint32_t xexSize;
	// Where the loader is in the file, and what it is doing (A8_XEX_*)
	uint32_t xexAt;
	uint8_t xexPhase;
	// Not in save states: the recompiler (Balanced and Fast) and the CPU cycles compiled code has run,
	// and how many of them are counted in owed
	struct Jit* jit;
	const uint8_t* jitMap;
	uint64_t ticks, done;
	bool jitOpen;
	// What ANTIC reads in each page, NULL where it isn't plain memory: the CPU's page, but for
	// $4000-$7FFF on the XL/XE, where ANTIC has its own bank bit
	const uint8_t* anticPage[256];
	// The computers' game is played with paddles, by its code
	bool paddles;
	// The picture, which each frame draws again
	uint32_t pixels[A8_WIDTH * A8_HEIGHT];
	// The disk in no drive (the game's while the save disk is in drive 1), and a message for the
	// player not yet shown
	struct A8Disk shelf;
	const char* notice;
	// What the map mode playfield was last made from: the lines of a row make the same one
	uint8_t pfKey[52];
	bool pfKeyed, pfBlank;
	// The DMA maps of the last few kinds of line
	struct DmaLine {
		uint8_t key[12], dma[116], name[116], chr[116], freeCycle[116], freeUpTo[116], lateFetch;
	} dmaLines[A8_DMA_LINES];
	uint8_t dmaLineCount, dmaLineNext;
	// Lines of the picture drawn whole with no player or missile on them, with the registers and
	// colours they were drawn from
	bool lineKept[A8_HEIGHT];
	uint8_t lineRegs[A8_HEIGHT][A8_WIDTH / 2];
	uint32_t lineColours[A8_HEIGHT][9];
	// Which of cycles 107-113 come after a playfield fetch, bit c - 107
	uint8_t lateFetch;
};

enum { A8_XEX_NONE, A8_XEX_WAIT, A8_XEX_LOAD, A8_XEX_INIT, A8_XEX_DONE };

static inline uint64_t a8Now(const struct A8* a) {
	return a->frameStart + (uint64_t) a->antic.line * 114 + (uint64_t) a->cycle;
}

// sio.c: disk images and the drives on the serial bus
bool a8DiskLoad(struct A8Disk* d, const uint8_t* data, size_t size, char* error, size_t errorSize);
void a8DiskFree(struct A8Disk* d);
// A blank single density disk formatted by DOS 2, to save games on
bool a8SaveDisk(struct A8Disk* d);
// A DOS 2 directory on the disk: sector 360's VTOC and a used entry at sector 361
bool a8DiskHasDos(const struct A8Disk* d);
// A byte the computer sent (SEROUT), and the command line going low or high (PBCTL's CB2)
void a8SioSend(struct A8* a, uint8_t byte);
void a8SioCommandLine(struct A8* a, bool asserted);
// The drive's next byte arrives when a8Now reaches a->sio.nextByte
void a8SioTick(struct A8* a);

// tape.c: the program recorder
bool a8TapeLoad(struct A8* a, const uint8_t* data, size_t size);
void a8TapeMotor(struct A8* a, bool on);
void a8TapeTick(struct A8* a);
// The serial input line as the tape drives it (SKSTAT bit 4): true at mark
bool a8TapeLine(const struct A8* a);
bool a8SioLine(const struct A8* a, bool* busy);
// A write to SKCTL resets POKEY's serial receiver: the byte arriving is lost
void a8TapeReceiverReset(struct A8* a);

// cart.c: the computers' cartridges
enum A8Cart a8CartDetect(const uint8_t* rom, size_t size);
// A byte from the cartridge's area ($8000-$BFFF), false if the cartridge doesn't drive it
bool a8CartRead(struct A8* a, uint16_t address, uint8_t* value);
// Whether the cartridge shows at a page, and where it reads from (NULL if not in one piece)
bool a8CartPage(const struct A8* a, uint16_t address, const uint8_t** at);
// An access to $D500-$D5FF
void a8CartControl(struct A8* a, uint16_t address, uint8_t value);
// A read of $D500-$D5FF: the board's register, or 0xFF where it has none
uint8_t a8CartControlRead(struct A8* a, uint16_t address);

// Whether the PIA pulls the interrupt line: a port's CA2/CB2 flag (bit 6) set by an input mode
// with its interrupt enabled (bit 3)
static inline bool a8PiaIrq(const struct A8* a) {
	return (a->pia.pactl & 0x68) == 0x48 || (a->pia.pbctl & 0x68) == 0x48;
}

// pixels.c: colour clocks with no player or missile on them, two pixels each, from their registers
// (1-8) and the colours of registers 0-8
void a8FillClocks(uint32_t* out, const uint8_t* reg, const uint32_t* pixel, int count);

#endif
