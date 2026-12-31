/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "atr.h"
#include "common/blip.h"
#include "common/state.h"
#include "cpu/jit.h"
#include "cpu/m6502.h"
#include "crc32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The Atari Lynx: a 65SC02 with 64K of RAM, Mikey (timers, the display, sound, interrupts) and
// Suzy (the sprite engine, hardware maths, the buttons and the cartridge). Time is the 16 MHz
// crystal's ticks: a CPU cycle is five of them. Timer 0 paces the scan lines and timer 2 counts
// them into frames, so a game sets its own frame rate.

// AtrPort.buttons
enum {
	LYNX_UP = 1, LYNX_DOWN = 2, LYNX_LEFT = 4, LYNX_RIGHT = 8, LYNX_A = 16, LYNX_B = 32, LYNX_OPTION_1 = 64,
	LYNX_OPTION_2 = 128, LYNX_PAUSE = 256
};

enum { WIDTH = 160, HEIGHT = 102, CYCLE_TICKS = 5 };

// The eight timers and, after them, the four sound channels, which count the same way
struct Timer {
	uint8_t backup, control, count;
	bool done, lastClock, borrowIn, borrowOut;
	// The tick of its last clock, and when it runs out next if it has a clock of its own
	uint64_t last, runsOut;
	// Sound channels only
	int8_t volume, output;
	uint8_t feedback;
	uint16_t shift;
	// The level of it the mix has: its output, but for Fast's mean of a channel stepping faster
	// than can be heard, which is summed (level by ticks) over the 16 µs up to cellAt
	int8_t heard;
	int32_t cellSum;
	uint64_t cellAt;
};

struct Lynx {
	struct M6502 cpu;
	uint8_t ram[0x10000];
	uint8_t boot[0x200];
	uint8_t mapctl;
	uint64_t ticks;
	bool streamOpen, pageMode;
	// Mikey
	struct Timer timer[12];
	uint8_t irqs, dispctl, iodir, iodat, sysctl, serctl;
	// The UART (ComLynx), clocked once every eight of timer 4's runs, when it last was and how
	// long a bit lasted. The ComLynx wire is shared, so a Lynx receives everything it sends.
	uint8_t prescale;
	uint64_t bitAt;
	uint32_t bitTicks;
	// Sending: the frame as it goes on the wire from bit 0 (the start bit, the byte, the ninth bit,
	// the stop bit), the bit it is at, the byte held to follow it, and the bit clocks still to
	// wait before the start bit, the holding register's freeing and TXEMPTY (or the tick it shows)
	uint16_t txWire;
	uint8_t txBit, txHold, txStartWait, txReadyWait, txEmptyWait;
	bool txActive, txHeld, txReady, txEmpty, txChained;
	uint64_t txEmptyAt;
	// Receiving: the wire read each bit clock (0 waiting for a start bit, 1-8 the byte, 9 the ninth
	// bit, 10 the stop bit) and whether the other Lynx pulled it low; then two bytes kept, with
	// their ninth bit and errors, the first of them showing
	uint8_t rxStep, rxShift, rxHead, rxCount, rxQueue[2], rxFlags[2], rxData;
	bool rxNinthIn, rxLinked, rxReady, rxNinth, parityError, framingError, rxBreak, overrun;
	uint64_t rxPushedAt;
	// With two Lynxes linked: the frames the other one put on the wire, until they are over
	struct WireFrame {
		uint64_t start;
		uint32_t bitTicks;
		uint16_t bits;
	} wire[8];
	uint8_t wireCount;
	uint16_t dispadr, lineAddress;
	uint8_t green[16], bluered[16];
	uint8_t atten[4], mpan, mstereo;
	int line;
	bool frameDone;
	uint64_t frameStart, frameTicks;
	// The earliest tick a timer runs out
	uint64_t timerDue;
	int soundLevel[2];
	// The tick of the clock the timers are being stepped for: a sound channel's step is heard then
	uint64_t clockAt;
	// Suzy: its address registers as bytes, the maths registers and the rest
	uint8_t reg[0x30];
	uint32_t abcd, efgh, jklm;
	uint16_t np;
	int signAB, signCD;
	uint8_t sprctl0, sprctl1, sprcoll, sprinit, sprsys, sprgo, busen;
	bool mathWarning, mathCarry, unsafe;
	uint8_t pen[16];
	// What the sprite engine's work costs, in twentieths of a tick
	uint32_t suzyTime;
	// The cartridge: a shift register picks the page, a counter the byte within it
	uint8_t* cart;
	uint32_t cartSize;
	uint8_t shifter;
	uint16_t counter;
	// Each of the two banks (CART0 and CART1 strobes): where it starts in the image, its size and
	// its page size as a shift; with AUDIN banking a second pair follows the first, picked by
	// the AUDIN pin
	uint32_t bankStart[4], bankSize[4];
	uint8_t bankShift[4];
	bool audinBanking;
	// 0 none, 1 left, 2 right, 3 180
	uint8_t rotation;
	bool strobe, addressData;
	// The cartridge's serial EEPROM (a 93Cx6): chip select and clock are two of the byte counter's
	// bits, data in and out share the AUDIN pin
	uint16_t eeprom[1024];
	uint8_t eepromBits, eepromState, eepromCount;
	uint32_t eepromShift;
	uint16_t eepromAddress, eepromOut;
	bool eepromClock, eepromDo, eepromWritable, eepromWide;
	struct AtrInput input;
	uint32_t palette[16];
	struct Blip blip;
	bool noBoot;
	// The recompiler (Balanced and Fast), and where it compiled code from
	struct Jit* jit;
	const uint8_t* jitMap;
	// The two-Lynx link: the other Lynx, the second one's last whole picture, the two side by
	// side, and the tick a slice of the run stops at
	struct Lynx* peer;
	uint32_t* shown;
	uint32_t* pair;
	uint64_t stopAt;
	// The next DRAM refresh, while one costs the CPU (refreshing), else UINT64_MAX. It follows from
	// the rest, so it isn't saved.
	uint64_t refreshAt;
	// The picture, which each frame with the display on draws again, and it turned
	uint32_t pixels[WIDTH * HEIGHT];
	uint32_t rotated[WIDTH * HEIGHT];
};

// A save state: all but the recompiler and the pictures
enum { STATE_SIZE = offsetof(struct Lynx, jit) };

// A frame with the display's timers stopped lasts a 60th of a second
enum { FRAME_LIMIT = 16000000 / 50 };

static void timerClock(struct Lynx* l, int i);

// --- Sound

static void mix(struct Lynx* l) {
	int level[2] = { 0, 0 };
	for (int i = 0; i < 4; i++) {
		int out = l->timer[8 + i].output;
		// MSTEREO's bits each cut a channel from one ear
		if (!(l->mstereo & (0x10 << i))) {
			level[0] += out;
		}
		if (!(l->mstereo & (0x01 << i))) {
			level[1] += out;
		}
	}
	uint32_t at = (uint32_t) (l->ticks - l->frameStart);
	int left = level[0] * 40, right = level[1] * 40;
	blipDelta2(&l->blip, at, left - l->soundLevel[0], right - l->soundLevel[1]);
	l->soundLevel[0] = left;
	l->soundLevel[1] = right;
	for (int i = 8; i < 12; i++) {
		l->timer[i].heard = l->timer[i].output;
		l->timer[i].cellAt = 0;
	}
}

// Fast hears a channel that steps more than once in this many ticks (16 µs: above 62.5 kHz) as
// its mean level over each such stretch
enum { SOUND_CELL = 256 };

// A channel's level in the mix moves to level, at a tick
static inline int hear(struct Lynx* l, const struct Timer* t, uint64_t at, int level) {
	int channel = (int) (t - l->timer) - 8;
	int delta = (level - t->heard) * 40;
	int left = l->mstereo & (0x10 << channel) ? 0 : delta;
	int right = l->mstereo & (0x01 << channel) ? 0 : delta;
	blipDelta2(&l->blip, (uint32_t) ((at < l->frameStart ? l->frameStart : at) - l->frameStart), left, right);
	l->soundLevel[0] += left;
	l->soundLevel[1] += right;
	return level;
}

// Fast's mean, up to a tick: each 16 µs behind it is heard at its mean level
static void soundMean(struct Lynx* l, struct Timer* t, uint64_t at) {
	if (at - t->cellAt > 2 * SOUND_CELL) {
		// Nothing summed lately: the level since the 16 µs began is the output
		t->cellAt = at & ~(uint64_t) (SOUND_CELL - 1);
		t->cellSum = 0;
	}
	while (at / SOUND_CELL != t->cellAt / SOUND_CELL) {
		uint64_t end = (t->cellAt | (SOUND_CELL - 1)) + 1;
		int mean = (t->cellSum + t->output * (int) (end - t->cellAt) + SOUND_CELL / 2) >> 8;
		if (mean != t->heard) {
			t->heard = (int8_t) hear(l, t, end, mean);
		}
		t->cellSum = 0;
		t->cellAt = end;
	}
	t->cellSum += t->output * (int) (at - t->cellAt);
	t->cellAt = at;
}

// A mean left unfinished when the channel stopped stepping fast: the output is heard again
static void soundSettle(struct Lynx* l, struct Timer* t) {
	if (t->cellAt && l->ticks - t->cellAt > 2 * SOUND_CELL) {
		if (t->heard != t->output) {
			t->heard = (int8_t) hear(l, t, t->cellAt + SOUND_CELL, t->output);
		}
		t->cellAt = 0;
	}
}

// A channel's counter ran out, steps times from the tick at, every ticks apart: each time its
// 12-bit shift register steps, fed by the exclusive-or of the taps FEEDBACK (and bit 7 of the
// control register) picks, and the output follows the new bit. Each step is heard at its own tick,
// whenever it is counted.
static void soundSteps(struct Lynx* l, struct Timer* t, uint64_t at, uint64_t every, uint64_t steps) {
	// FEEDBACK's bits tap bits 0-5, 10 and 11 of the shift register
	unsigned taps = (t->feedback & 0x3F) | (t->feedback & 0xC0) << 4 | (t->control & 0x80);
	unsigned shift = t->shift;
	int volume = t->volume;
	bool integrate = t->control & 0x20;
	bool mean = atrMode == ATR_FAST && every && every < SOUND_CELL;
	for (; steps; steps--, at += every) {
		if (mean) {
			soundMean(l, t, at);
		}
		unsigned parity = (unsigned) __builtin_parity(shift & taps);
		shift = (shift << 1 | (parity ^ 1)) & 0xFFF;
		int out = shift & 1 ? volume : -volume;
		if (integrate) {
			// The volume is added or taken away each step
			out += t->output;
			out = out > 127 ? 127 : out < -128 ? -128 : out;
		}
		t->output = (int8_t) out;
		if (!mean && out != t->heard) {
			t->heard = (int8_t) hear(l, t, at, out);
		}
	}
	t->shift = (uint16_t) shift;
}

// The chains: 0 to 2 to 4, and 1 to 3, 5, 7 and the four sound channels, back to 1
static const int8_t linkedTimer[12] = { 2, 3, 4, 5, -1, 7, -1, 8, 9, 10, 11, 1 };

// Whether the CPU needn't stop when timer i runs out: nothing it does then can be seen before
// Mikey is next accessed or the frame ends, when all the timers are brought up to now (timersNow).
// That leaves out the display's timers, one that interrupts, the serial port's clock while a byte
// is on the wire, and one whose clock is carried on to any of those. A sound channel's steps are
// heard at their own ticks whenever they are counted.
static bool uartBusy(const struct Lynx* l);

static bool lazy(const struct Lynx* l, int i) {
	for (;;) {
		if (i == 0 || i == 2 || (i == 4 ? uartBusy(l) : i < 8 && (l->timer[i].control & 0x80))) {
			return false;
		}
		i = linkedTimer[i];
		if (i < 0 || (l->timer[i].control & 7) != 7) {
			return true;
		}
	}
}

// --- The display

// Whether the display fetches the given line from RAM
static bool fetching(const struct Lynx* l, int line) {
	return (l->dispctl & 1) && line >= 3 && line < 3 + HEIGHT;
}

// DRAM refresh takes the bus for 4 ticks every 256, unless the display is fetching a line, which
// refreshes the RAM as it goes
static bool refreshing(const struct Lynx* l) {
	return !fetching(l, l->line);
}

static void refreshCheck(struct Lynx* l) {
	if (!refreshing(l)) {
		l->refreshAt = UINT64_MAX;
	} else if (l->refreshAt == UINT64_MAX) {
		l->refreshAt = (l->ticks | 255) + 1;
	}
}

static __attribute__((noinline)) void refresh(struct Lynx* l) {
	while (l->refreshAt <= l->ticks) {
		l->ticks += 4;
		l->refreshAt += 256;
	}
}

static void makePalette(struct Lynx* l) {
	for (int i = 0; i < 16; i++) {
		uint32_t r = l->bluered[i] & 15, g = l->green[i] & 15, b = l->bluered[i] >> 4;
		l->palette[i] = r * 17 << 16 | g * 17 << 8 | b * 17;
	}
}

// Timer 0 ran out: a scan line. The first three of a frame are blank; then 102 lines of 80 bytes.
static void scanLine(struct Lynx* l) {
	if (l->line == 3) {
		l->lineAddress = l->dispadr;
	}
	if (l->line >= 3 && l->line < 3 + HEIGHT) {
		uint32_t* out = l->pixels + (size_t) (l->line - 3) * WIDTH;
		if (l->dispctl & 1) {
			bool flip = l->dispctl & 2;
			for (int x = 0; x < 80; x++) {
				uint8_t byte = l->ram[(uint16_t) (flip ? l->lineAddress - x : l->lineAddress + x)];
				if (flip) {
					out[x * 2] = l->palette[byte & 15];
					out[x * 2 + 1] = l->palette[byte >> 4];
				} else {
					out[x * 2] = l->palette[byte >> 4];
					out[x * 2 + 1] = l->palette[byte & 15];
				}
			}
			l->lineAddress += flip ? -80 : 80;
		} else {
			for (int x = 0; x < WIDTH; x++) {
				out[x] = l->palette[0];
			}
		}
	}
	l->line++;
	refreshCheck(l);
}

// --- Timers

// The ninth bit: the byte's parity, even or odd, or with parity off the PAREVEN bit itself
static bool ninthBit(const struct Lynx* l, uint8_t data) {
	bool odd = __builtin_parity(data);
	return l->serctl & 0x10 ? (l->serctl & 1 ? odd : !odd) : l->serctl & 1;
}

// The UART's interrupt is a level: while its cause lasts, clearing it in INTRST doesn't hold
static void uartIrq(struct Lynx* l) {
	if (((l->serctl & 0x80) && l->txReady) || ((l->serctl & 0x40) && l->rxReady)) {
		l->irqs |= 0x10;
	}
}

static void rxShow(struct Lynx* l) {
	l->rxReady = l->rxCount;
	if (l->rxCount) {
		uint8_t flags = l->rxFlags[l->rxHead];
		l->rxData = l->rxQueue[l->rxHead];
		l->rxNinth = flags & 1;
		l->parityError = flags & 2;
		l->framingError = flags & 4;
		l->rxBreak = flags & 8;
	}
}

// A byte in: a second waits behind the first if the other Lynx was sending while it came, or the
// first has been there 800 µs; otherwise it takes the last one's place, an overrun
static void rxPush(struct Lynx* l, uint8_t data, uint8_t flags, uint64_t now) {
	bool room = !l->rxCount || (l->rxCount == 1 && (l->rxLinked || now - l->rxPushedAt >= 800 * 16));
	if (!room) {
		l->overrun = true;
	}
	int slot = (l->rxHead + l->rxCount - !room) & 1;
	l->rxQueue[slot] = data;
	l->rxFlags[slot] = flags;
	l->rxPushedAt = now;
	l->rxCount += room;
	rxShow(l);
}

// The wire as this Lynx drives it, high when idle
static bool txLevel(const struct Lynx* l) {
	return !l->txActive || l->txStartWait || (l->txWire >> l->txBit & 1);
}

// The other Lynx's frames on the wire at a tick: a low bit from either wins
static bool peerLevel(struct Lynx* l, uint64_t at) {
	while (l->wireCount && l->wire[0].start + 11u * l->wire[0].bitTicks <= at) {
		memmove(l->wire, l->wire + 1, --l->wireCount * sizeof(l->wire[0]));
	}
	bool level = true;
	for (int i = 0; i < l->wireCount && l->wire[i].start <= at; i++) {
		level &= l->wire[i].bits >> ((at - l->wire[i].start) / l->wire[i].bitTicks) & 1;
	}
	return level;
}

// A frame goes on the wire a bit from now, where the other Lynx sees it if the driver is the
// open-collector one that shares the wire
static void txPublish(struct Lynx* l, uint64_t now) {
	struct Lynx* peer = l->peer;
	if (peer && (l->serctl & 4) && peer->wireCount < 8 && l->bitTicks) {
		peer->wire[peer->wireCount++] = (struct WireFrame) { now + l->bitTicks, l->bitTicks, l->txWire };
		peer->timerDue = 0;
	}
}

static void txBegin(struct Lynx* l, uint8_t data) {
	l->txWire = (uint16_t) (data << 1 | ninthBit(l, data) << 9 | 0x400);
	l->txBit = 0;
	l->txActive = true;
	l->txReady = l->txEmpty = l->txChained = false;
	l->txEmptyWait = 0;
	l->txEmptyAt = 0;
}

// The wire read at a bit clock: a low start bit, eight bits, the ninth, then the stop bit
static void rxClock(struct Lynx* l, bool level, bool linked, uint64_t now) {
	if (!l->rxStep) {
		if (!level) {
			l->rxStep = 1;
			l->rxShift = 0;
			l->rxLinked = linked;
		}
		return;
	}
	l->rxLinked |= linked;
	if (l->rxStep <= 8) {
		l->rxShift |= (uint8_t) (level << (l->rxStep++ - 1));
	} else if (l->rxStep == 9) {
		l->rxNinthIn = level;
		l->rxStep = 10;
	} else {
		bool parity = l->rxNinthIn != ninthBit(l, l->rxShift);
		rxPush(l, l->rxShift, (uint8_t) (l->rxNinthIn | parity << 1 | !level << 2 | (!level && !l->rxShift) << 3), now);
		l->rxStep = 0;
		uartIrq(l);
	}
}

// Timer 4 is the serial clock. While TXBRK holds the wire low nothing moves; otherwise each bit
// clock reads the wire, then the transmitter steps: a write to an idle one waits a bit clock
// before its start bit, frees the holding register at the second, and TXEMPTY shows a bit clock
// after the stop bit; a held byte follows straight on
static void uartClock(struct Lynx* l) {
	if (l->serctl & 2) {
		l->txEmpty = false;
		return;
	}
	l->prescale = (l->prescale + 1) & 7;
	if (l->prescale) {
		return;
	}
	uint64_t const now = l->clockAt;
	if (l->bitAt) {
		l->bitTicks = (uint32_t) (now - l->bitAt);
	}
	l->bitAt = now;
	bool own = txLevel(l), peer = peerLevel(l, now);
	rxClock(l, own && peer, !peer, now);
	if (!l->txActive) {
		if (l->txHeld) {
			if (l->txReadyWait && --l->txReadyWait) {
				return;
			}
			l->txHeld = false;
			txBegin(l, l->txHold);
			txPublish(l, now);
			l->txReady = true;
			l->txReadyWait = 0;
			uartIrq(l);
		} else if (l->txEmptyWait && !--l->txEmptyWait) {
			l->txEmpty = true;
		}
		return;
	}
	if (!l->txReady && l->txReadyWait && !--l->txReadyWait) {
		l->txReady = true;
		uartIrq(l);
	}
	if (l->txStartWait) {
		if (!--l->txStartWait) {
			txPublish(l, now);
		}
		return;
	}
	if (++l->txBit < 11) {
		return;
	}
	l->txActive = false;
	l->txReady = true;
	if (l->txHeld) {
		l->txHeld = false;
		txBegin(l, l->txHold);
		txPublish(l, now);
		l->txReady = l->txChained = true;
		l->txReadyWait = 0;
	} else {
		l->txEmptyWait = !l->txChained;
		l->txEmptyAt = l->txChained ? now + 1 : 0;
		l->txChained = false;
	}
	uartIrq(l);
}

static void txWrite(struct Lynx* l, uint8_t value) {
	if (!l->txActive && !(l->serctl & 2)) {
		txBegin(l, value);
		l->txStartWait = 1;
		l->txReadyWait = 2;
	} else {
		l->txHold = value;
		l->txHeld = true;
		l->txReady = l->txEmpty = false;
	}
	uartIrq(l);
}

static void serctlWrite(struct Lynx* l, uint8_t value) {
	bool wasBreak = l->serctl & 2;
	l->serctl = value;
	if (value & 8) {
		l->parityError = l->framingError = l->overrun = l->rxBreak = false;
	}
	if (value & 2) {
		l->txEmpty = l->txReady = false;
	} else if (wasBreak && !l->txActive && l->txHeld) {
		l->txReadyWait = 3;
	} else if (!l->txActive && !l->txHeld) {
		l->txEmpty = l->txReady = true;
	}
}

static uint8_t serctlRead(struct Lynx* l) {
	if (l->txEmptyAt && l->ticks >= l->txEmptyAt) {
		l->txEmpty = true;
		l->txEmptyAt = 0;
	}
	return (uint8_t) (l->txReady << 7 | l->rxReady << 6 | l->txEmpty << 5 | l->parityError << 4 | l->overrun << 3
		| l->framingError << 2 | l->rxBreak << 1 | l->rxNinth);
}

static uint8_t serdatRead(struct Lynx* l) {
	uint8_t data = l->rxData;
	if (l->rxCount) {
		l->rxHead ^= 1;
		l->rxCount--;
	}
	rxShow(l);
	uartIrq(l);
	return data;
}

// Timer 4 is lazy while the UART has nothing under way
static bool uartBusy(const struct Lynx* l) {
	return l->txActive || l->txHeld || l->txEmptyWait || l->rxStep || l->wireCount;
}

static void timerUnderflow(struct Lynx* l, int i) {
	struct Timer* t = &l->timer[i];
	t->done = true;
	t->borrowOut = true;
	t->count = t->control & 0x10 ? t->backup : 0;
	if (i < 8) {
		// Timer 4 is the serial port's clock and interrupts through it
		if ((t->control & 0x80) && i != 4) {
			l->irqs |= 1 << i;
		}
		if (i == 4) {
			uartClock(l);
		}
		if (i == 0) {
			scanLine(l);
		} else if (i == 2) {
			l->line = 0;
			l->frameDone = true;
			refreshCheck(l);
		}
	} else {
		soundSteps(l, t, l->clockAt, 0, 1);
	}
	int linked = linkedTimer[i];
	if (linked >= 0 && (l->timer[linked].control & 7) == 7) {
		timerClock(l, linked);
	}
}

static void timerClock(struct Lynx* l, int i) {
	struct Timer* t = &l->timer[i];
	if (!(t->control & 8) || (t->done && !(t->control & 0x10))) {
		return;
	}
	t->borrowOut = false;
	if (t->count == 0) {
		timerUnderflow(l, i);
	} else {
		t->count--;
	}
}

// Brings a timer with its own clock up to now. Its clocks before the one it runs out on only
// count it down, so those go in one step.
static void timerNow(struct Lynx* l, int i) {
	struct Timer* t = &l->timer[i];
	unsigned select = t->control & 7;
	t->runsOut = UINT64_MAX;
	if (i >= 8) {
		soundSettle(l, t);
	}
	if (select == 7 || !(t->control & 8)) {
		return;
	}
	uint64_t const period = (uint64_t) 16 << select;
	uint64_t clocks = (l->ticks - t->last) >> (4 + select);
	if (i >= 8 && (t->control & 0x10) && clocks > t->count && (l->timer[linkedTimer[i]].control & 7) != 7) {
		// A sound channel that reloads and clocks no other timer: its steps in a row
		uint64_t rest = clocks - (t->count + 1u);
		uint64_t every = t->backup + 1u;
		soundSteps(l, t, t->last + (t->count + 1u) * period, every * period, 1 + rest / every);
		t->done = true;
		t->borrowOut = !(rest % every);
		t->count = (uint8_t) (t->backup - rest % every);
		t->last += clocks * period;
	} else while (clocks) {
		if (t->done && !(t->control & 0x10)) {
			t->last += clocks * period;
			break;
		}
		if (clocks <= t->count) {
			t->count -= (uint8_t) clocks;
			t->borrowOut = false;
			t->last += clocks * period;
			break;
		}
		clocks -= t->count + 1u;
		t->last += (t->count + 1u) * period;
		t->count = 0;
		l->clockAt = t->last;
		timerClock(l, i);
	}
	if (!t->done || (t->control & 0x10)) {
		t->runsOut = t->last + (t->count + 1u) * period;
	}
}

// The next look is due when the first timer runs out or the RAM is next refreshed; the sound
// changed meanwhile is mixed
static void timersDone(struct Lynx* l) {
	uint64_t due = l->refreshAt;
	for (int i = 0; i < 12; i++) {
		if (l->timer[i].runsOut < due && !lazy(l, i)) {
			due = l->timer[i].runsOut;
		}
	}
	l->timerDue = due;
}

// All of them, for a look at their registers
static void timersNow(struct Lynx* l) {
	for (int i = 0; i < 12; i++) {
		timerNow(l, i);
	}
	timersDone(l);
}

// The CPU's interrupt line: the UART's interrupt goes through while SERCTL enables one of its causes
static inline uint8_t irqLine(const struct Lynx* l) {
	return l->irqs & (l->serctl & 0xC0 ? 0xFF : 0xEF);
}

// Those that have run out
static inline void timers(struct Lynx* l) {
	if (l->ticks >= l->timerDue) {
		refresh(l);
		for (int i = 0; i < 12; i++) {
			if (l->timer[i].runsOut <= l->ticks && !lazy(l, i)) {
				timerNow(l, i);
			}
		}
		timersDone(l);
	}
	l->cpu.irq = irqLine(l);
}

// --- Suzy

static inline uint16_t reg16(const struct Lynx* l, int at) {
	return l->reg[at] | l->reg[at + 1] << 8;
}

static inline void setReg16(struct Lynx* l, int at, uint16_t value) {
	l->reg[at] = value;
	l->reg[at + 1] = value >> 8;
}

enum {
	TMPADR = 0x00, TILTACUM = 0x02, HOFF = 0x04, VOFF = 0x06, VIDBAS = 0x08, COLLBAS = 0x0A, VIDADR = 0x0C,
	COLLADR = 0x0E, SCBNEXT = 0x10, SPRDLINE = 0x12, HPOSSTRT = 0x14, VPOSSTRT = 0x16, SPRHSIZ = 0x18, SPRVSIZ = 0x1A,
	STRETCH = 0x1C, TILT = 0x1E, SPRDOFF = 0x20, SPRVPOS = 0x22, COLLOFF = 0x24, VSIZACUM = 0x26, HSIZOFF = 0x28,
	VSIZOFF = 0x2A, SCBADR = 0x2C, PROCADR = 0x2E
};

static inline uint8_t suzyRam(struct Lynx* l, uint16_t address) {
	return l->ram[address];
}

// A sprite's data line, read a few bits at a time. The shifter refuses a read that would take
// its very last bit, so the line's final bit is never used.
struct Bits {
	uint16_t address, end;
	uint32_t shift;
	int have, left;
};

static bool bits(struct Lynx* l, struct Bits* b, int count, unsigned* value) {
	if (count >= b->left) {
		return false;
	}
	b->left -= count;
	while (b->have < count) {
		b->shift = b->shift << 8 | suzyRam(l, b->address++);
		b->have += 8;
	}
	b->have -= count;
	*value = b->shift >> b->have & ((1u << count) - 1);
	return true;
}

// A collision group (eight pixels of the screen) a row writes, preserves, or reads and writes
enum { COLL_WRITE = 1, COLL_KEEP = 2, COLL_BOTH = 4 };

struct Sprite {
	int type;
	uint8_t collision, hit;
	bool collide, everOn;
	// One row's work: pens decoded, packets, pixels made and how many landed, pixels XORed, and
	// the collision groups touched; clipped when the far edge stopped a 1-bit row with source left
	unsigned pens, packets, made, drawn, xored;
	uint8_t groups[WIDTH / 8];
	bool clipped;
};

// One pixel of a sprite: what is drawn and what collides depends on the sprite's type and pen
static void pixel(struct Lynx* l, struct Sprite* s, int x, int y, uint8_t pen) {
	if ((unsigned) x >= WIDTH || (unsigned) y >= HEIGHT) {
		return;
	}
	s->everOn = true;
	s->drawn++;
	bool transparent, quiet;
	switch (s->type) {
	case 0:
	case 1:
		// Background: drawn everywhere, never collides (type 0 still marks the buffer)
		transparent = false;
		quiet = true;
		break;
	case 2:
		transparent = pen == 0 || pen == 15;
		quiet = pen == 0 || pen == 14;
		break;
	case 3:
		transparent = pen == 0 || pen == 15;
		quiet = pen == 0;
		break;
	case 5:
		transparent = pen == 0;
		quiet = true;
		break;
	case 6:
	case 7:
		transparent = pen == 0;
		quiet = pen == 0 || pen == 14;
		break;
	default:
		transparent = quiet = pen == 0;
		break;
	}
	uint16_t offset = (uint16_t) (y * 80 + (x >> 1));
	bool left = !(x & 1);
	if (s->collide) {
		uint16_t at = reg16(l, COLLBAS) + offset;
		if (s->type == 0 && pen != 14) {
			uint8_t byte = l->ram[at];
			l->ram[at] = left ? (byte & 0x0F) | s->collision << 4 : (byte & 0xF0) | s->collision;
			s->groups[x >> 3] |= COLL_WRITE;
		} else if (!quiet) {
			// The collision buffer keeps the number of the last sprite at each pixel; a sprite
			// remembers the highest number it lands on
			uint8_t byte = l->ram[at];
			uint8_t old = left ? byte >> 4 : byte & 15;
			if (old > s->hit) {
				s->hit = old;
			}
			l->ram[at] = left ? (byte & 0x0F) | s->collision << 4 : (byte & 0xF0) | s->collision;
			s->groups[x >> 3] |= COLL_BOTH;
		} else if (pen == 14 && (s->type == 0 || s->type == 2 || s->type >= 6)) {
			s->groups[x >> 3] |= COLL_KEEP;
		}
		if (l->jitMap && l->jitMap[at]) {
			jitWritten(l->jit, at, 1);
		}
	}
	if (!transparent) {
		uint16_t at = reg16(l, VIDBAS) + offset;
		uint8_t byte = l->ram[at];
		uint8_t value = pen;
		if (s->type == 6) {
			value ^= left ? byte >> 4 : byte & 15;
		}
		l->ram[at] = left ? (byte & 0x0F) | value << 4 : (byte & 0xF0) | (value & 15);
		s->xored += s->type == 6;
		if (l->jitMap && l->jitMap[at]) {
			jitWritten(l->jit, at, 1);
		}
	}
}

// Draws one line of sprite data from x along dx, each source pixel hsize/256 pixels wide, and
// returns how many bytes of it Suzy fetched. A line stops at the first pixel past the far edge.
static unsigned spriteLine(struct Lynx* l, struct Sprite* s, uint16_t from, uint16_t to, int x, int y, int dx,
	int bpp, bool literal, uint32_t accum) {
	struct Bits b = { .address = from, .end = to, .left = (uint16_t) (to - from) * 8 };
	uint16_t hsize = reg16(l, SPRHSIZ);
	unsigned value = 0;
	for (;;) {
		unsigned count = 1;
		bool repeat = false;
		if (!literal) {
			unsigned header;
			if (!bits(l, &b, 5, &header) || header == 0) {
				break;
			}
			s->packets++;
			repeat = !(header & 0x10);
			count = (header & 15) + 1;
			if (repeat && !bits(l, &b, bpp, &value)) {
				break;
			}
		}
		while (count--) {
			if (!repeat && !bits(l, &b, bpp, &value)) {
				return (uint16_t) (b.address - from);
			}
			s->pens++;
			uint8_t pen = l->pen[value & 15];
			accum += hsize;
			int width = accum >> 8;
			accum &= 0xFF;
			s->made += width;
			for (int w = 0; w < width; w++) {
				pixel(l, s, x, y, pen);
				x += dx;
			}
			if ((dx > 0 && x >= WIDTH) || (dx < 0 && x < 0)) {
				struct Bits rest = b;
				unsigned next;
				s->clipped = bpp == 1 && (count || (bits(l, &rest, literal ? 1 : 5, &next) && (literal || next)));
				return (uint16_t) (b.address - from);
			}
		}
	}
	return (uint16_t) (b.address - from);
}

// What drawing one row cost, in twentieths of a tick. Suzy is a pipeline: fetching (source and
// screen bytes share the bus), decoding pens and packet headers and making pixels overlap, and the
// slowest sets the pace; collision, XOR and stretch and tilt come on top. The last eight screen
// bytes drain from the pixel FIFO while the next row starts, and a 1-bit row the far edge cuts
// short skips its natural end. A row off the top or bottom only walks its pens if it's heading
// for the screen, and one that starts past the far edge stops at once.
static uint32_t rowTime(const struct Sprite* s, unsigned fetched, int y, int dy, int depth) {
	if ((unsigned) y >= HEIGHT) {
		return (y < 0) == (dy > 0) ? (72 + 2 * s->pens) * 20 : 20 * 20;
	}
	if (!s->drawn && s->pens <= 1) {
		return 46 * 20 + 10;
	}
	unsigned bytes = (s->drawn + 1) / 2;
	uint32_t bus = 50 * fetched + 56 * (bytes > 8 ? bytes - 8 : 0);
	uint32_t decode = 39 * s->pens + 60 * s->packets, make = 40 * s->made + 60 * s->packets;
	uint32_t time = 72 * 20 + (bus > decode ? (bus > make ? bus : make) : (decode > make ? decode : make));
	time += 40 * ((s->xored + 1) / 2);
	if (s->clipped) {
		time -= 5 * 20;
	}
	for (int g = 0; g < WIDTH / 8; g++) {
		uint8_t c = s->groups[g];
		time += c & COLL_BOTH || c == (COLL_WRITE | COLL_KEEP) ? 269 : c & COLL_KEEP ? 78 : c ? 85 : 0;
	}
	if (depth >= 2) {
		time += 8 * 20;
	}
	if (depth == 3) {
		time += 18 * 20;
	}
	return time;
}

// Draws the list of sprites SCBNEXT heads, as SPRGO starts it
static void sprites(struct Lynx* l) {
	l->suzyTime = 0;
	int guard = 0;
	// The four quadrants in the order they are drawn, for each starting quadrant: down-right,
	// down-left, up-right, up-left as bit 0 left, bit 1 up
	static const uint8_t order[4][4] = { { 0, 2, 3, 1 }, { 1, 0, 2, 3 }, { 2, 3, 1, 0 }, { 3, 1, 0, 2 } };
	while (reg16(l, SCBNEXT) >> 8 && guard++ < 4096) {
		uint16_t scb = reg16(l, SCBNEXT);
		setReg16(l, SCBADR, scb);
		l->sprctl0 = suzyRam(l, scb);
		l->sprctl1 = suzyRam(l, scb + 1);
		l->sprcoll = suzyRam(l, scb + 2);
		setReg16(l, SCBNEXT, suzyRam(l, scb + 3) | suzyRam(l, scb + 4) << 8);
		uint16_t at = scb + 5;
		// Its five-byte header is read even when it's skipped
		l->suzyTime += 12 * 20;
		if (l->sprctl1 & 4) {
			continue;
		}
		setReg16(l, SPRDLINE, suzyRam(l, at) | suzyRam(l, at + 1) << 8);
		setReg16(l, HPOSSTRT, suzyRam(l, at + 2) | suzyRam(l, at + 3) << 8);
		setReg16(l, VPOSSTRT, suzyRam(l, at + 4) | suzyRam(l, at + 5) << 8);
		at += 6;
		// The rest of the block as deep as SPRCTL1 says: sizes, then stretch, then tilt. Stretch
		// and tilt not loaded are zero.
		int depth = l->sprctl1 >> 4 & 3;
		// Setting up an active one, longer for the sizes, stretch, tilt and pens it loads
		l->suzyTime += (55 + (depth ? 4 + 4 * depth : 0) + (l->sprctl1 & 8 ? 0 : 8)) * 20;
		setReg16(l, STRETCH, 0);
		setReg16(l, TILT, 0);
		static const int words[4] = { 0, 2, 3, 4 };
		static const int regs[4] = { SPRHSIZ, SPRVSIZ, STRETCH, TILT };
		for (int k = 0; k < words[depth]; k++) {
			setReg16(l, regs[k], suzyRam(l, at) | suzyRam(l, at + 1) << 8);
			at += 2;
		}
		if (!(l->sprctl1 & 8)) {
			// A block ending at $xxFA has room for only twelve pens
			int count = (at & 0xFF) == 0xFA ? 6 : 8;
			for (int k = 0; k < count; k++) {
				uint8_t byte = suzyRam(l, at + k);
				l->pen[k * 2] = byte >> 4;
				l->pen[k * 2 + 1] = byte & 15;
			}
		}
		struct Sprite s = { .type = l->sprctl0 & 7, .collision = l->sprcoll & 15,
			.collide = !(l->sprcoll & 0x20) && !(l->sprsys & 0x20) };
		int bpp = (l->sprctl0 >> 6) + 1;
		bool literal = l->sprctl1 & 0x80;
		int flip = (l->sprctl0 & 0x20 ? 1 : 0) | (l->sprctl0 & 0x10 ? 2 : 0);
		int start = (l->sprctl1 & 1) | (l->sprctl1 & 2);
		int hpos = (int16_t) reg16(l, HPOSSTRT) - (int16_t) reg16(l, HOFF);
		int vpos = (int16_t) reg16(l, VPOSSTRT) - (int16_t) reg16(l, VOFF);
		int quadrant = 0;
		int dir = order[start][0] ^ flip, size = order[start][0], first = dir;
		int dx = dir & 1 ? -1 : 1, dy = dir & 2 ? -1 : 1;
		int y = vpos;
		uint32_t vaccum = size & 2 ? 0 : reg16(l, VSIZOFF);
		int16_t tiltAccum = 0;
		for (;;) {
			uint16_t line = reg16(l, SPRDLINE);
			uint8_t offset = suzyRam(l, line);
			setReg16(l, SPRDLINE, line + offset);
			// Reading the offset, and turning away a line that changes quadrant or makes no rows
			l->suzyTime += 2 * 20;
			if (offset <= 1) {
				if (offset == 0) {
					break;
				}
				l->suzyTime += 18 * 20;
				// The next quadrant starts from the origin again, a pixel over when it goes the
				// other way from the first, so the origin's row or column isn't drawn twice
				quadrant = (quadrant + 1) & 3;
				size = order[start][quadrant];
				dir = size ^ flip;
				dx = dir & 1 ? -1 : 1;
				dy = dir & 2 ? -1 : 1;
				y = vpos;
				vaccum = size & 2 ? 0 : reg16(l, VSIZOFF);
				if ((dir & 2) != (first & 2)) {
					y += dy;
				}
				continue;
			}
			vaccum += reg16(l, SPRVSIZ);
			int rows = (int16_t) (vaccum >> 8);
			vaccum &= 0xFF;
			if (rows <= 0) {
				l->suzyTime += 18 * 20;
			}
			for (int row = 0; row < rows; row++) {
				int x = hpos;
				if ((dir & 1) != (first & 1)) {
					x += dx;
				}
				s.pens = s.packets = s.made = s.drawn = s.xored = 0;
				s.clipped = false;
				memset(s.groups, 0, sizeof(s.groups));
				unsigned fetched = spriteLine(l, &s, line + 1, line + offset, x, y, dx, bpp, literal,
					size & 1 ? 0 : reg16(l, HSIZOFF));
				l->suzyTime += rowTime(&s, fetched, y, dy, depth);
				y += dy;
				// Tilt moves each row's start, stretch widens it; both carry on into the next
				// quadrant, and the stretched size stays in the register
				tiltAccum = (int16_t) (tiltAccum + (int16_t) reg16(l, TILT));
				hpos += tiltAccum >> 8;
				tiltAccum &= 0xFF;
				setReg16(l, SPRHSIZ, reg16(l, SPRHSIZ) + reg16(l, STRETCH));
			}
			if (l->sprsys & 0x10) {
				setReg16(l, SPRVSIZ, reg16(l, SPRVSIZ) + (int16_t) reg16(l, STRETCH) * rows);
			}
		}
		uint16_t depository = scb + reg16(l, COLLOFF);
		if (l->jitMap && l->jitMap[depository]) {
			jitWritten(l->jit, depository, 1);
		}
		if (s.collide && (s.type == 2 || s.type == 3 || s.type == 4 || s.type == 6 || s.type == 7)) {
			l->ram[depository] = s.hit;
		}
		if (l->sprgo & 4) {
			// Everon: whether any of the sprite landed on the screen
			l->ram[depository] = s.everOn ? l->ram[depository] & 0x7F : l->ram[depository] | 0x80;
		}
	}
}

// Suzy works through a sprite list only while the CPU sleeps, and loses about 150 ticks of a line
// the display fetches. An interrupt wakes the CPU, and Suzy waits for it to sleep again; one the
// CPU won't take would keep it awake for good, so then Suzy finishes.
static void suzyWait(struct Lynx* l) {
	const struct Timer* t = &l->timer[0];
	while (l->suzyTime) {
		if (irqLine(l) && !(l->cpu.p & FLAG_I)) {
			return;
		}
		uint64_t length = (uint64_t) (t->backup + 1) << (4 + (t->control & 7));
		uint64_t pace = fetching(l, l->line) && length > 300 ? length - 150 : length;
		uint64_t left = ((uint64_t) l->suzyTime * length + 20 * pace - 1) / (20 * pace);
		uint64_t until = l->timerDue > l->ticks ? l->timerDue : l->ticks;
		until = l->ticks + left < until ? l->ticks + left : until;
		uint64_t work = (until - l->ticks) * pace * 20 / length;
		l->suzyTime = work >= l->suzyTime ? 0 : l->suzyTime - (uint32_t) work;
		l->ticks = until;
		timers(l);
	}
}

static void multiply(struct Lynx* l) {
	uint16_t ab = l->abcd >> 16, cd = l->abcd & 0xFFFF;
	l->mathWarning = l->mathCarry = false;
	if (l->sprsys & 0x80) {
		// Signed: the operands were made positive as they were written
		l->signAB = 1;
		if (ab & 0x8000) {
			ab = (ab ^ 0xFFFF) + 1;
			l->signAB = -1;
		}
		l->abcd = (uint32_t) ab << 16 | cd;
	}
	uint32_t result = (uint32_t) ab * cd;
	if ((l->sprsys & 0x80) && l->signAB + l->signCD == 0) {
		result = ~result + 1;
	}
	l->efgh = result;
	if (l->sprsys & 0x40) {
		uint64_t sum = (uint64_t) l->jklm + result;
		l->mathCarry = sum >> 32;
		l->jklm = (uint32_t) sum;
	}
}

static void divide(struct Lynx* l) {
	l->mathWarning = l->mathCarry = false;
	if (l->np) {
		l->abcd = l->efgh / l->np;
		l->jklm = l->efgh % l->np;
	} else {
		l->abcd = 0xFFFFFFFF;
		l->jklm = 0;
		l->mathWarning = true;
	}
}

// The EEPROM sees the counter change: bit 7 is its chip select, bit 1 its clock. A command is a
// start bit, two bits of opcode and the address; a read then shifts sixteen bits out, a write
// takes sixteen in.
static void eeprom(struct Lynx* l) {
	bool select = l->counter & 0x80, clock = l->counter & 2;
	bool rising = clock && !l->eepromClock;
	l->eepromClock = clock;
	if (!select) {
		l->eepromState = 0;
		l->eepromDo = true;
		return;
	}
	if (!rising) {
		return;
	}
	bool in = (l->iodir & 0x10) && (l->iodat & 0x10);
	int words = 1 << l->eepromBits;
	switch (l->eepromState) {
	case 0:
		// Waiting for the start bit
		if (in) {
			l->eepromState = 1;
			l->eepromShift = 0;
			l->eepromCount = 2 + l->eepromBits;
		}
		break;
	case 1:
		l->eepromShift = l->eepromShift << 1 | in;
		if (--l->eepromCount == 0) {
			unsigned opcode = l->eepromShift >> l->eepromBits & 3;
			l->eepromAddress = l->eepromShift & (words - 1);
			if (opcode == 2) {
				l->eepromOut = l->eeprom[l->eepromAddress];
				l->eepromState = 2;
				l->eepromCount = 16;
				l->eepromDo = false;
			} else if (opcode == 1) {
				l->eepromState = 3;
				l->eepromShift = 0;
				l->eepromCount = 16;
			} else if (opcode == 3) {
				if (l->eepromWritable) {
					l->eeprom[l->eepromAddress] = 0xFFFF;
				}
				l->eepromState = 4;
			} else {
				// Write enable and disable, and erase all
				unsigned kind = l->eepromAddress >> (l->eepromBits - 2);
				if (kind == 3) {
					l->eepromWritable = true;
				} else if (kind == 0) {
					l->eepromWritable = false;
				} else if (kind == 2 && l->eepromWritable) {
					memset(l->eeprom, 0xFF, sizeof(l->eeprom));
				}
				l->eepromState = 4;
			}
		}
		break;
	case 2:
		l->eepromDo = l->eepromOut & 0x8000;
		l->eepromOut <<= 1;
		if (--l->eepromCount == 0) {
			l->eepromState = 4;
		}
		break;
	case 3:
		l->eepromShift = l->eepromShift << 1 | in;
		if (--l->eepromCount == 0) {
			if (l->eepromWritable) {
				l->eeprom[l->eepromAddress] = l->eepromShift;
			}
			l->eepromDo = true;
			l->eepromState = 4;
		}
		break;
	default:
		l->eepromDo = true;
		break;
	}
}

static uint8_t cartRead(struct Lynx* l, int bank) {
	if (l->audinBanking && (l->iodir & 0x10) && (l->iodat & 0x10)) {
		bank += 2;
	}
	uint8_t value = 0xFF;
	if (l->cart && l->bankSize[bank]) {
		uint8_t shift = l->bankShift[bank];
		uint32_t address = ((uint32_t) l->shifter << shift) + (l->counter & ((1u << shift) - 1));
		value = l->cart[l->bankStart[bank] + address % l->bankSize[bank]];
	}
	if (!l->strobe) {
		l->counter = (l->counter + 1) & 0x7FF;
		eeprom(l);
	}
	return value;
}

static void cartStrobe(struct Lynx* l, bool strobe) {
	// The strobe's rising edge shifts the address data bit into the page register; while it is
	// high the byte counter is held at zero
	if (strobe) {
		l->counter = 0;
		eeprom(l);
		if (!l->strobe) {
			l->shifter = l->shifter << 1 | l->addressData;
		}
	}
	l->strobe = strobe;
}

static uint8_t suzyRead(struct Lynx* l, uint8_t at) {
	if (at < 0x30) {
		return l->reg[at];
	}
	switch (at) {
	case 0x52: return l->abcd;
	case 0x53: return l->abcd >> 8;
	case 0x54: return l->abcd >> 16;
	case 0x55: return l->abcd >> 24;
	case 0x56: return l->np;
	case 0x57: return l->np >> 8;
	case 0x60: return l->efgh;
	case 0x61: return l->efgh >> 8;
	case 0x62: return l->efgh >> 16;
	case 0x63: return l->efgh >> 24;
	case 0x6C: return l->jklm;
	case 0x6D: return l->jklm >> 8;
	case 0x6E: return l->jklm >> 16;
	case 0x6F: return l->jklm >> 24;
	case 0x88:
		return 0x01;
	case 0x92:
		// Polling for the end of a sprite list waits as sleeping would
		suzyWait(l);
		return (l->mathWarning ? 0x40 : 0) | (l->mathCarry ? 0x20 : 0) | (l->sprsys & 0x18) | (l->unsafe ? 4 : 0) |
			(l->suzyTime ? 1 : 0);
	case 0xB0: {
		uint32_t b = l->input.port[0].buttons;
		// A game drawn sideways is played with the Lynx held sideways, so the pad turns with the
		// picture: up on the turned picture is a direction along the Lynx's own screen
		if (l->rotation == 1 || l->rotation == 2) {
			bool left = l->rotation == 1;
			uint32_t d = b & 15;
			b &= ~15u;
			b |= d & LYNX_UP ? (left ? LYNX_RIGHT : LYNX_LEFT) : 0;
			b |= d & LYNX_DOWN ? (left ? LYNX_LEFT : LYNX_RIGHT) : 0;
			b |= d & LYNX_LEFT ? (left ? LYNX_UP : LYNX_DOWN) : 0;
			b |= d & LYNX_RIGHT ? (left ? LYNX_DOWN : LYNX_UP) : 0;
		}
		// A game that turns the screen over for left-handed play (SPRSYS bit 3) has Suzy turn the
		// pad over too
		if (l->sprsys & 8) {
			uint32_t d = b & 15;
			b = (b & ~15u) | (d & LYNX_UP ? LYNX_DOWN : 0) | (d & LYNX_DOWN ? LYNX_UP : 0)
				| (d & LYNX_LEFT ? LYNX_RIGHT : 0) | (d & LYNX_RIGHT ? LYNX_LEFT : 0);
		}
		return (b & LYNX_UP ? 0x80 : 0) | (b & LYNX_DOWN ? 0x40 : 0) | (b & LYNX_LEFT ? 0x20 : 0)
			| (b & LYNX_RIGHT ? 0x10 : 0) | (b & LYNX_OPTION_1 ? 8 : 0) | (b & LYNX_OPTION_2 ? 4 : 0)
			| (b & LYNX_B ? 2 : 0) | (b & LYNX_A ? 1 : 0);
	}
	case 0xB1:
		return l->input.port[0].buttons & LYNX_PAUSE ? 1 : 0;
	case 0xB2:
	case 0xB3:
		return cartRead(l, at - 0xB2);
	default:
		return 0xFF;
	}
}

static void suzyWrite(struct Lynx* l, uint8_t at, uint8_t value) {
	if (at == 0xB2 || at == 0xB3) {
		// A write to the cartridge steps its byte counter as a read does: EEPROM drivers clock
		// the chip with both
		if (!l->strobe) {
			l->counter = (l->counter + 1) & 0x7FF;
			eeprom(l);
		}
		return;
	}
	if (at < 0x30) {
		// Writing a register's low byte clears its high one
		l->reg[at] = value;
		if (!(at & 1)) {
			l->reg[at + 1] = 0;
		}
		return;
	}
	switch (at) {
	case 0x52:
		l->abcd = (l->abcd & 0xFFFF0000) | value;
		break;
	case 0x53:
		l->abcd = (l->abcd & 0xFFFF00FF) | value << 8;
		if (l->sprsys & 0x80) {
			uint16_t cd = l->abcd & 0xFFFF;
			l->signCD = 1;
			if (cd & 0x8000) {
				cd = (cd ^ 0xFFFF) + 1;
				l->signCD = -1;
			}
			l->abcd = (l->abcd & 0xFFFF0000) | cd;
		}
		break;
	case 0x54:
		l->abcd = (l->abcd & 0x0000FFFF) | (uint32_t) value << 16;
		break;
	case 0x55:
		l->abcd = (l->abcd & 0x00FFFFFF) | (uint32_t) value << 24;
		multiply(l);
		break;
	case 0x56:
		l->np = value;
		break;
	case 0x57:
		l->np = (l->np & 0x00FF) | value << 8;
		break;
	case 0x60:
		l->efgh = (l->efgh & 0xFFFF0000) | value;
		break;
	case 0x61:
		l->efgh = (l->efgh & 0xFFFF00FF) | value << 8;
		break;
	case 0x62:
		l->efgh = (l->efgh & 0x0000FFFF) | (uint32_t) value << 16;
		break;
	case 0x63:
		l->efgh = (l->efgh & 0x00FFFFFF) | (uint32_t) value << 24;
		divide(l);
		break;
	case 0x6C:
		l->jklm = (l->jklm & 0xFFFF0000) | value;
		l->mathCarry = false;
		break;
	case 0x6D:
		l->jklm = (l->jklm & 0xFFFF00FF) | value << 8;
		break;
	case 0x6E:
		l->jklm = (l->jklm & 0x0000FFFF) | (uint32_t) value << 16;
		break;
	case 0x6F:
		l->jklm = (l->jklm & 0x00FFFFFF) | (uint32_t) value << 24;
		break;
	case 0x80:
		l->sprctl0 = value;
		break;
	case 0x81:
		l->sprctl1 = value;
		break;
	case 0x82:
		l->sprcoll = value;
		break;
	case 0x83:
		l->sprinit = value;
		break;
	case 0x90:
		l->busen = value;
		break;
	case 0x91:
		l->sprgo = value;
		if ((value & 1) && (l->busen & 1)) {
			sprites(l);
		}
		break;
	case 0x92:
		l->sprsys = value;
		if (value & 4) {
			l->unsafe = false;
		}
		break;
	}
}

// --- Mikey

static uint8_t mikeyRead(struct Lynx* l, uint8_t at) {
	if (at < 0x40) {
		struct Timer* t = &l->timer[at < 0x20 ? at >> 2 : 8 + ((at - 0x20) >> 3)];
		if (at < 0x20) {
			switch (at & 3) {
			case 0:
				return t->backup;
			case 1:
				return t->control;
			case 2:
				return t->count;
			default:
				return (t->done ? 8 : 0) | (t->lastClock ? 4 : 0) | (t->borrowIn ? 2 : 0) | (t->borrowOut ? 1 : 0);
			}
		}
		switch (at & 7) {
		case 0:
			return t->volume;
		case 1:
			return t->feedback;
		case 2:
			return t->output;
		case 3:
			return t->shift;
		case 4:
			return t->backup;
		case 5:
			return t->control;
		case 6:
			return t->count;
		default:
			return (t->shift >> 4 & 0xF0) | (t->done ? 8 : 0) | (t->borrowOut ? 1 : 0);
		}
	}
	switch (at) {
	case 0x40:
	case 0x41:
	case 0x42:
	case 0x43:
		return l->atten[at - 0x40];
	case 0x44:
		return l->mpan;
	case 0x50:
		return l->mstereo;
	case 0x80:
	case 0x81:
		return l->irqs;
	case 0x84:
	case 0x85:
		return 0;
	case 0x88:
		return 0x01;
	case 0x8B:
		// The pins as read: outputs give what was written; of the inputs only AUDIN, the EEPROM's
		// data out, is ever high (the external power pin high would mean the battery is failing)
		return (l->iodat & l->iodir) | (~l->iodir & (l->eepromDo ? 0x10 : 0));
	case 0x8C:
		return serctlRead(l);
	case 0x8D:
		return serdatRead(l);
	case 0x92:
		return l->dispctl;
	default:
		if (at >= 0xA0 && at < 0xB0) {
			return l->green[at - 0xA0];
		}
		if (at >= 0xB0 && at < 0xC0) {
			return l->bluered[at - 0xB0];
		}
		return 0xFF;
	}
}

// A borrow in written to a timer or sound channel is one clock of it, counting or not
static void borrowClock(struct Lynx* l, struct Timer* t) {
	if (t->count) {
		t->count--;
	} else {
		l->clockAt = l->ticks;
		timerUnderflow(l, (int) (t - l->timer));
	}
}

static void mikeyWrite(struct Lynx* l, uint8_t at, uint8_t value) {
	if (at < 0x40) {
		struct Timer* t = &l->timer[at < 0x20 ? at >> 2 : 8 + ((at - 0x20) >> 3)];
		int reg = at < 0x20 ? at & 3 : -1;
		if (at >= 0x20) {
			switch (at & 7) {
			case 0:
				t->volume = (int8_t) value;
				return;
			case 1:
				t->feedback = value;
				return;
			case 2:
				t->output = (int8_t) value;
				mix(l);
				return;
			case 3:
				t->shift = (t->shift & 0xF00) | value;
				return;
			case 4:
				reg = 0;
				break;
			case 5:
				reg = 1;
				break;
			case 6:
				reg = 2;
				break;
			default:
				t->shift = (t->shift & 0x0FF) | (value & 0xF0) << 4;
				t->done = value & 8;
				if (value & 2) {
					borrowClock(l, t);
					timerNow(l, (int) (t - l->timer));
					timersDone(l);
				}
				return;
			}
		}
		switch (reg) {
		case 0:
			t->backup = value;
			break;
		case 1:
			// Bit 6 clears the done flag and isn't kept
			if (value & 0x40) {
				t->done = false;
			}
			t->control = value & ~0x40;
			t->last = l->ticks & ~(((uint64_t) 16 << (t->control & 7)) - 1);
			break;
		case 2:
			t->count = value;
			break;
		default:
			t->done = value & 8;
			t->borrowOut = value & 1;
			break;
		}
		if (reg == 3 && (value & 2)) {
			borrowClock(l, t);
		}
		timerNow(l, (int) (t - l->timer));
		timersDone(l);
		return;
	}
	switch (at) {
	case 0x40:
	case 0x41:
	case 0x42:
	case 0x43:
		l->atten[at - 0x40] = value;
		break;
	case 0x44:
		l->mpan = value;
		break;
	case 0x50:
		l->mstereo = value;
		mix(l);
		break;
	case 0x80:
		l->irqs &= ~value;
		uartIrq(l);
		break;
	case 0x81:
		l->irqs |= value;
		break;
	case 0x91:
		// CPUSLEEP
		suzyWait(l);
		break;
	case 0x87:
		l->sysctl = value;
		cartStrobe(l, value & 1);
		break;
	case 0x8A:
		l->iodir = value;
		break;
	case 0x8B:
		l->iodat = value;
		l->addressData = value & 2;
		break;
	case 0x8C:
		serctlWrite(l, value);
		break;
	case 0x8D:
		txWrite(l, value);
		break;
	case 0x92:
		l->dispctl = value;
		refreshCheck(l);
		break;
	case 0x94:
		l->dispadr = (l->dispadr & 0xFF00) | value;
		break;
	case 0x95:
		l->dispadr = (l->dispadr & 0x00FF) | value << 8;
		break;
	default:
		if (at >= 0xA0 && at < 0xB0) {
			l->green[at - 0xA0] = value;
			makePalette(l);
		} else if (at >= 0xB0 && at < 0xC0) {
			l->bluered[at - 0xB0] = value;
			makePalette(l);
		}
		break;
	}
}

// --- The bus

// Mikey serves the timers and then the sound channels one 16 MHz tick each, every microsecond, and
// a register of one waits for its turn: timer i's is tick 8 + i, the timers counting at tick 0
static __attribute__((noinline)) void mikeyTurn(struct Lynx* l, uint16_t address) {
	if ((address & 0xC0) == 0) {
		unsigned turn = address & 0x20 ? 8 + (address >> 3 & 3) : address >> 2 & 7;
		l->ticks += (turn + 8 - (unsigned) l->ticks) & 15;
	}
}

static inline uint8_t memoryRead(struct Lynx* l, uint16_t address) {
	if (address >= 0xFC00) {
		if (address < 0xFD00) {
			if (!(l->mapctl & 1)) {
				// Suzy's registers answer three ticks late; a cartridge byte takes seven more
				l->ticks += (address & 0xFE) == 0xB2 ? 7 : 3;
				return suzyRead(l, address);
			}
		} else if (address < 0xFE00) {
			if (!(l->mapctl & 2)) {
				mikeyTurn(l, address);
				timersNow(l);
				timers(l);
				return mikeyRead(l, address);
			}
		} else if (address == 0xFFF9) {
			return l->mapctl;
		} else if (address >= 0xFFFA) {
			if (!(l->mapctl & 8)) {
				return l->boot[address & 0x1FF];
			}
		} else if (address < 0xFFF8 && !(l->mapctl & 4)) {
			return l->boot[address & 0x1FF];
		}
	}
	return l->ram[address];
}

static inline uint8_t busRead(struct Lynx* l, uint16_t address) {
	// Page mode: an instruction byte fetched while the CPU's instruction stream is open keeps the
	// RAM's row and takes a tick less, except at the start of each 16 bytes. Data reads and
	// writes close the stream. Off until MAPCTL is first written, and when its bit 7 is set.
	bool fetch = address == (uint16_t) (l->cpu.pc - 1);
	unsigned page = fetch & l->streamOpen & ((address & 15) != 0) & l->pageMode;
	l->ticks += CYCLE_TICKS - page;
	l->streamOpen = fetch;
	return memoryRead(l, address);
}

// An instruction's data, never part of its stream, even at the address of its last byte
static inline uint8_t busData(struct Lynx* l, uint16_t address) {
	l->ticks += CYCLE_TICKS;
	l->streamOpen = false;
	return memoryRead(l, address);
}

// Where the RAM stops being plain: Suzy, Mikey, the boot ROM and MAPCTL, as MAPCTL leaves them
static uint32_t ramTop(const struct Lynx* l) {
	return !(l->mapctl & 1) ? 0xFC00 : !(l->mapctl & 2) ? 0xFD00 : !(l->mapctl & 4) ? 0xFE00 : 0xFFF8;
}

static inline void busWrite(struct Lynx* l, uint16_t address, uint8_t value) {
	l->ticks += CYCLE_TICKS;
	l->streamOpen = false;
	if (address < 0xFC00) {
		l->ram[address] = value;
		if (l->jitMap && l->jitMap[address]) {
			jitWritten(l->jit, address, 1);
		}
		return;
	}
	if (address < 0xFD00) {
		if (!(l->mapctl & 1)) {
			suzyWrite(l, address, value);
			return;
		}
	} else if (address < 0xFE00) {
		if (!(l->mapctl & 2)) {
			mikeyTurn(l, address);
			timersNow(l);
			timers(l);
			mikeyWrite(l, address, value);
			// What it wrote may make a timer one the CPU stops for
			timersDone(l);
			return;
		}
	} else if (address == 0xFFF9) {
		l->mapctl = value;
		l->pageMode = !(value & 0x80);
		if (l->jit) {
			jitMemory(l->jit, ramTop(l), l->pageMode);
		}
		return;
	}
	// Writes under the ROM reach the RAM
	l->ram[address] = value;
	if (l->jitMap && l->jitMap[address]) {
		jitWritten(l->jit, address, 1);
	}
}

#define M6502_BUS struct Lynx
#define M6502_RD(m, a) busRead(m, a)
#define M6502_RD_DATA(m, a) busData(m, a)
#define M6502_WR(m, a, v) busWrite(m, a, v)
#define M6502_NAME(x) lynxCpu##x
#define M6502_CMOS 1
#include "cpu/m6502.inc"

static void power(struct Lynx* l) {
	memset(&l->cpu, 0, sizeof(l->cpu));
	memset(l->ram, 0xFF, sizeof(l->ram));
	memset(l->timer, 0, sizeof(l->timer));
	l->timerDue = 0;
	memset(l->reg, 0, sizeof(l->reg));
	l->mapctl = 0;
	l->pageMode = l->streamOpen = false;
	l->prescale = l->txBit = l->txStartWait = l->txReadyWait = l->txEmptyWait = 0;
	l->rxStep = l->rxHead = l->rxCount = l->wireCount = 0;
	l->bitAt = l->txEmptyAt = l->rxPushedAt = 0;
	l->bitTicks = 0;
	l->txActive = l->txHeld = l->txChained = l->rxReady = l->rxNinth = false;
	l->parityError = l->framingError = l->rxBreak = l->overrun = false;
	l->txReady = l->txEmpty = true;
	l->irqs = 0;
	l->dispctl = 0;
	l->line = 0;
	l->refreshAt = UINT64_MAX;
	refreshCheck(l);
	l->shifter = 0;
	l->counter = 0;
	l->strobe = false;
	l->sprsys = 0;
	l->suzyTime = 0;
	l->mstereo = 0;
	l->eepromState = 0;
	l->eepromDo = true;
	l->eepromWritable = false;
	l->cpu.s = 0xFF;
	l->cpu.p = FLAG_I | FLAG_U;
	lynxCpuReset(l, &l->cpu);
}

// --- The recompiler's view of the Lynx


// A data access outside the plain RAM, as the bus makes it
static uint8_t jitRead(void* console, uint16_t address) {
	struct Lynx* l = console;
	l->ticks += CYCLE_TICKS;
	l->streamOpen = false;
	return memoryRead(l, address);
}

static void jitWrite(void* console, uint16_t address, uint8_t value) {
	busWrite(console, address, value);
}

static void jitStep(void* console) {
	struct Lynx* l = console;
	lynxCpuStep(l, &l->cpu);
}

static uint64_t jitDue(void* console, bool* leave) {
	struct Lynx* l = console;
	timers(l);
	uint64_t end = l->frameStart + FRAME_LIMIT;
	end = end < l->stopAt ? end : l->stopAt;
	*leave = l->frameDone || l->ticks >= end;
	return l->timerDue < end ? l->timerDue : end;
}

static void jitStart(struct Lynx* l) {
	struct JitConsole io = {
		.console = l,
		.cpu = &l->cpu,
		.ticks = &l->ticks,
		.ram = l->ram,
		.ramTop = ramTop(l),
		.cmos = 1,
		.accessTicks = CYCLE_TICKS,
		.saving = l->pageMode,
		.mask = 15,
		.open = &l->streamOpen,
		.step = jitStep,
		.due = jitDue,
		.read = jitRead,
		.write = jitWrite,
	};
	l->jit = jitCreate(&io);
	l->jitMap = l->jit ? jitCodeMap(l->jit) : NULL;
}

static void* createOne(const struct AtrGame* game) {
	const uint8_t* data = game->data;
	size_t size = game->size;
	bool homebrew = size > 10 && data[0] == 0x80 && data[1] == 0x08 && !memcmp(data + 6, "BS93", 4);
	struct Lynx* l = calloc(1, sizeof(*l));
	if (!l) {
		return NULL;
	}
	// Atari's boot ROM if there is one, else arqATR's own (boot.s)
	static const uint8_t ownBoot[0x200] = {
#include "boot.inc"
	};
	memcpy(l->boot, game->bios && game->biosSize == 0x200 ? game->bios : ownBoot, 0x200);
	unsigned pageSize[2] = { 0, 0 };
	// Every cartridge gets a 93C46 unless its header or the table names another chip
	l->eepromBits = 6;
	memset(l->eeprom, 0xFF, sizeof(l->eeprom));
	if (size > 64 && !memcmp(data, "LYNX", 4)) {
		static const uint8_t bits[6] = { 6, 6, 8, 8, 10, 10 };
		if ((data[60] & 7) < 6) {
			l->eepromBits = bits[data[60] & 7];
		}
		pageSize[0] = data[4] | data[5] << 8;
		pageSize[1] = data[6] | data[7] << 8;
		l->rotation = data[58] == 1 ? 1 : data[58] == 2 ? 2 : 0;
		data += 64;
		size -= 64;
	}
	// What the table knows of the game overrides the header
	uint32_t crc = arqCrc32(data, size);
	static const struct {
		uint32_t crc;
		uint16_t bank0, bank1, flags;
	} games[] = {
#include "games.inc"
	};
	for (size_t i = 0; i < sizeof(games) / sizeof(games[0]); i++) {
		if (games[i].crc != crc) {
			continue;
		}
		if (games[i].bank0) {
			pageSize[0] = games[i].bank0;
		}
		pageSize[1] = games[i].bank1;
		uint16_t f = games[i].flags;
		l->rotation = f & 2 ? 1 : f & 4 ? 2 : f & 8 ? 3 : f & 1 ? 0 : l->rotation;
		l->audinBanking = f & 16;
		l->eepromBits = f & 0x40 ? 8 : f & 0x80 ? 9 : f & 0x100 ? 10 : f & 0x200 ? 11 : 6;
		if (l->eepromBits > 10) {
			l->eepromBits = 10;
		}
	}
	blipInit(&l->blip, 16000000.0, ATR_SAMPLE_RATE);
	makePalette(l);
	power(l);
	if (homebrew) {
		// A program for RAM: loaded where its header says and started there, with the hardware
		// as the boot ROM would leave it
		// The header's length counts the header itself, which stays out of memory
		uint16_t load = data[2] << 8 | data[3];
		uint16_t length = data[4] << 8 | data[5];
		memset(l->ram, 0, sizeof(l->ram));
		for (size_t i = 10; i < size && i < length; i++) {
			l->ram[(uint16_t) (load + i - 10)] = data[i];
		}
		l->cpu.pc = load;
		l->cpu.p = 0x34;
		// What the boot ROM sets before it loads: 60 Hz lines and frames, the display on in
		// colour, the serial rate, a black palette, and RAM under the ROM and vectors
		static const uint8_t boot[][2] = {
			{ 0x00, 158 }, { 0x01, 0x18 }, { 0x08, 104 }, { 0x09, 0x1F }, { 0x92, 0x09 }, { 0x93, 0x29 },
		};
		for (size_t i = 0; i < sizeof(boot) / sizeof(boot[0]); i++) {
			mikeyWrite(l, boot[i][0], boot[i][1]);
		}
		for (uint8_t at = 0xA0; at < 0xC0; at++) {
			mikeyWrite(l, at, 0);
		}
		l->mapctl = 0x0C;
		l->pageMode = true;
		l->noBoot = true;
		return l;
	}
	// Without a header a cartridge's pages are 256 bytes for each 64K it holds. One converter
	// wrote headers claiming twice the page size of whole 256K cartridges: a claim of twice a
	// whole image's size is halved. (Smaller homebrew images with 2K pages are what they say.)
	uint32_t rounded = 0x10000;
	while (rounded < size) {
		rounded <<= 1;
	}
	if (!pageSize[0]) {
		pageSize[0] = rounded / 256;
	} else if (!pageSize[1] && pageSize[0] >= 2048 && size == rounded && pageSize[0] * 256 >= rounded * 2) {
		pageSize[0] /= 2;
	}
	uint32_t start = 0;
	for (int bank = 0; bank < 4; bank++) {
		unsigned pages = pageSize[bank & 1];
		if (bank >= 2 && !l->audinBanking) {
			pages = 0;
		}
		l->bankShift[bank] = pages >= 2048 ? 11 : pages >= 1024 ? 10 : pages >= 512 ? 9 : 8;
		l->bankStart[bank] = start;
		l->bankSize[bank] = pages * 256;
		start += pages * 256;
	}
	l->cartSize = start > size ? start : (uint32_t) size;
	l->cart = malloc(l->cartSize);
	memset(l->cart, 0xFF, l->cartSize);
	memcpy(l->cart, data, size);
	return l;
}

static void destroyOne(struct Lynx* l) {
	if (getenv("ATR_DEBUG")) {
		fprintf(stderr, "cart %X page shift %d, frame %llu ticks, pc %04X%s\n", l->cartSize, l->bankShift[0],
			(unsigned long long) l->frameTicks, l->cpu.pc, l->cpu.jammed ? ", CPU jammed" : "");
	}
	if (getenv("ATR_DEBUG")) {
		for (int i = 0; i < 12; i++) {
			fprintf(stderr, "t%d b%02X c%02X n%02X%s ", i, l->timer[i].backup, l->timer[i].control, l->timer[i].count,
				l->timer[i].done ? "d" : "");
		}
		fprintf(stderr, "\nirqs %02X serctl %02X\n", l->irqs, l->serctl);
	}
	jitDestroy(l->jit);
	free(l->cart);
	free(l->shown);
	free(l->pair);
	free(l);
}

static void destroy(void* console) {
	struct Lynx* l = console;
	if (l->peer) {
		destroyOne(l->peer);
	}
	destroyOne(l);
}

// With the link option, a second Lynx with the same game on the other end of a ComLynx cable; it
// starts from a copy of the first's save and keeps its own to itself
static void* create(const struct AtrGame* game, char* error, size_t errorSize) {
	struct Lynx* l = createOne(game);
	const char* link = game->option ? game->option("lynx_link") : NULL;
	if (!l || !link || strcmp(link, "two")) {
		return l;
	}
	struct Lynx* peer = createOne(game);
	if (!peer || !(peer->shown = calloc(WIDTH * HEIGHT, sizeof(uint32_t)))
		|| !(l->pair = calloc(2 * WIDTH * HEIGHT, sizeof(uint32_t)))) {
		if (peer) {
			destroyOne(peer);
		}
		destroyOne(l);
		return NULL;
	}
	l->peer = peer;
	peer->peer = l;
	// The second is switched on half a frame after the first: two Lynxes in exact step would put
	// every byte on the wire at the same moment
	peer->ticks = peer->frameStart = 16000000 / 120;
	return l;
}

static void resetOne(struct Lynx* l) {
	if (!l->noBoot) {
		power(l);
	}
	if (l->jit) {
		jitFlush(l->jit);
	}
}

static void reset(void* console, bool hard) {
	struct Lynx* l = console;
	resetOne(l);
	if (l->peer) {
		resetOne(l->peer);
	}
}

// Runs to the end of the frame, or with two Lynxes linked to a tick or the end of the frame,
// whichever comes first; the second Lynx keeps its last whole picture and carries on through its
// frames' ends
static void runTo(struct Lynx* l, uint64_t until) {
	// A frame ends when timer 2 says so; with the display's timers stopped, after a 60th of a
	// second
	static int trace = -1;
	if (trace < 0) {
		trace = getenv("ATR_TRACE") ? atoi(getenv("ATR_TRACE")) : 0;
	}
	// Exact keeps the interpreter; Balanced and Fast run compiled code, with the same results
	if (atrMode == ATR_EXACT) {
		if (l->jit) {
			jitDestroy(l->jit);
			l->jit = NULL;
			l->jitMap = NULL;
		}
	} else if (!l->jit) {
		jitStart(l);
	}
	bool second = l->shown;
	while (!l->frameDone && l->ticks - l->frameStart < FRAME_LIMIT && l->ticks < until) {
		l->stopAt = until;
		if (l->jit && !trace && jitRun(l->jit)) {
			if (second && l->frameDone) {
				memcpy(l->shown, l->pixels, sizeof(l->pixels));
				l->frameDone = false;
			}
			continue;
		}
		if (trace > 0) {
			trace--;
			fprintf(stderr, "%04X a%02X x%02X y%02X s%02X p%02X irq%02X map%02X\n", l->cpu.pc, l->cpu.a, l->cpu.x, l->cpu.y,
				l->cpu.s, l->cpu.p, l->irqs, l->mapctl);
		}
		lynxCpuStep(l, &l->cpu);
		timers(l);
		if (second && l->frameDone) {
			memcpy(l->shown, l->pixels, sizeof(l->pixels));
			l->frameDone = false;
		}
	}
	// Compiled code may stop with something due that the interpreter would have run by now
	timers(l);
	l->stopAt = UINT64_MAX;
}

// The sound channels' steps up to here are this frame's
static void endFrame(struct Lynx* l) {
	timersNow(l);
	l->frameTicks = l->ticks - l->frameStart;
	blipEnd(&l->blip, (uint32_t) l->frameTicks);
	l->frameStart = l->ticks;
}

// Two Lynxes in step, a slice at a time: what the first sends reaches the second as it happens,
// and what the second sends reaches the first a slice late at most. That stays under half a bit
// on the wire, so the first never misses the start of a frame.
enum { SLICE_TICKS = 512 };

static uint64_t slice(const struct Lynx* l) {
	uint32_t a = l->bitTicks, b = l->peer->bitTicks, bit = !a || (b && b < a) ? b : a;
	return bit && bit < 2 * SLICE_TICKS ? bit / 2 : SLICE_TICKS;
}

static void run(void* console, const struct AtrInput* input) {
	struct Lynx* l = console;
	struct Lynx* peer = l->peer;
	l->input = *input;
	l->frameDone = false;
	if (!peer) {
		runTo(l, UINT64_MAX);
		endFrame(l);
		return;
	}
	peer->input = *input;
	peer->input.port[0] = input->port[1];
	while (!l->frameDone && l->ticks - l->frameStart < FRAME_LIMIT) {
		runTo(l, l->ticks + slice(l));
		runTo(peer, l->ticks);
	}
	endFrame(l);
	endFrame(peer);
}

static void picture(struct Lynx* l, const uint32_t* pixels, struct AtrVideo* v) {
	if (l->rotation == 1 || l->rotation == 2) {
		// A game held sideways: the picture turned a quarter, left or right
		for (int y = 0; y < HEIGHT; y++) {
			for (int x = 0; x < WIDTH; x++) {
				int to = l->rotation == 1 ? (WIDTH - 1 - x) * HEIGHT + y : x * HEIGHT + (HEIGHT - 1 - y);
				l->rotated[to] = pixels[y * WIDTH + x];
			}
		}
		v->pixels = l->rotated;
		v->width = HEIGHT;
		v->height = WIDTH;
		v->pitch = HEIGHT;
		v->aspect = (double) HEIGHT / WIDTH;
		return;
	}
	if (l->rotation == 3) {
		for (int i = 0; i < WIDTH * HEIGHT; i++) {
			l->rotated[i] = pixels[WIDTH * HEIGHT - 1 - i];
		}
		v->pixels = l->rotated;
	} else {
		v->pixels = pixels;
	}
	v->width = WIDTH;
	v->height = HEIGHT;
	v->pitch = WIDTH;
	v->aspect = (double) WIDTH / HEIGHT;
}

// Two Lynxes side by side
static void video(void* console, struct AtrVideo* v) {
	struct Lynx* l = console;
	picture(l, l->pixels, v);
	if (!l->peer) {
		return;
	}
	struct AtrVideo second;
	picture(l->peer, l->peer->shown, &second);
	for (int y = 0; y < v->height; y++) {
		memcpy(l->pair + y * 2 * v->width, v->pixels + y * v->pitch, v->width * sizeof(uint32_t));
		memcpy(l->pair + (y * 2 + 1) * v->width, second.pixels + y * second.pitch, v->width * sizeof(uint32_t));
	}
	v->pixels = l->pair;
	v->pitch = v->width *= 2;
	v->aspect *= 2;
}

static int audio(void* console, int16_t* samples, int max) {
	struct Lynx* l = console;
	int count = blipRead(&l->blip, samples, max);
	if (l->peer) {
		int16_t other[2048];
		for (int done = 0; done < count;) {
			int n = blipRead(&l->peer->blip, other, count - done < 1024 ? count - done : 1024);
			if (!n) {
				break;
			}
			for (int i = 0; i < n * 2; i++) {
				int sum = samples[done * 2 + i] + other[i];
				samples[done * 2 + i] = (int16_t) (sum < -32768 ? -32768 : sum > 32767 ? 32767 : sum);
			}
			done += n;
		}
	}
	return count;
}

// The rate the display's timers are set to: timer 0 counts a line's ticks and timer 2, clocked by
// timer 0, a frame's lines; each runs out after its reload value plus one counts. Measured frames come
// out a few ticks longer or shorter.
static double fps(void* console) {
	struct Lynx* l = console;
	const struct Timer* lines = &l->timer[0];
	const struct Timer* frame = &l->timer[2];
	unsigned const select = lines->control & 7;
	if ((lines->control & 0x18) == 0x18 && select != 7 && (frame->control & 0x18) == 0x18 && (frame->control & 7) == 7) {
		return 16000000.0 / ((double) (frame->backup + 1) * (lines->backup + 1) * (16u << select));
	}
	return l->frameTicks ? 16000000.0 / l->frameTicks : 60.0;
}

// With two Lynxes, the second follows the first, with its picture: its frames end halfway through the
// first one's
static size_t stateSize(void* console) {
	struct Lynx* l = console;
	return l->peer ? 2 * STATE_SIZE + sizeof(l->pixels) : STATE_SIZE;
}

static bool stateSave(void* console, uint8_t* data) {
	struct Lynx* l = console;
	memcpy(data, l, STATE_SIZE);
	stateClear(data, offsetof(struct Lynx, cart), sizeof(l->cart), NULL, 0);
	if (l->peer) {
		memcpy(data + STATE_SIZE, l->peer, STATE_SIZE);
		stateClear(data + STATE_SIZE, offsetof(struct Lynx, cart), sizeof(l->cart), NULL, 0);
		memcpy(data + 2 * STATE_SIZE, l->peer->pixels, sizeof(l->pixels));
	}
	return true;
}

// A state brought into the range a Lynx can be in, or false if it is for another game
static bool loaded(struct Lynx* s, const struct Lynx* l) {
	if (s->cartSize != l->cartSize) {
		return false;
	}
	// What the cartridge's header and the options set. The boot ROM stays the state's: it may be in the
	// middle of starting the game, and this Lynx may have the other one.
	s->cart = l->cart;
	memcpy(s->bankStart, l->bankStart, sizeof(s->bankStart));
	memcpy(s->bankSize, l->bankSize, sizeof(s->bankSize));
	memcpy(s->bankShift, l->bankShift, sizeof(s->bankShift));
	s->audinBanking = l->audinBanking;
	s->rotation = l->rotation;
	s->eepromBits = l->eepromBits;
	s->eepromWide = l->eepromWide;
	s->noBoot = l->noBoot;
	STATE_BELOW(s->eepromAddress, 1u << s->eepromBits);
	STATE_BELOW(s->eepromState, 5);
	// The timers with a clock of their own caught up at the frame's end
	for (int i = 0; i < 12; i++) {
		struct Timer* t = &s->timer[i];
		if ((t->control & 8) && (t->control & 7) != 7 && (t->last > s->ticks || s->ticks - t->last > 1u << 24)) {
			t->last = s->ticks;
		}
		STATE_WITHIN(t->cellSum, -(1 << 24), 1 << 24);
		bool* const flags[] = { &t->done, &t->lastClock, &t->borrowIn, &t->borrowOut };
		for (int k = 0; k < 4; k++) {
			STATE_BOOL(*flags[k]);
		}
	}
	if (s->frameStart > s->ticks || s->ticks - s->frameStart > 1u << 24) {
		s->frameStart = s->ticks;
	}
	// The serial port: a frame is eleven bits, two bytes wait, eight frames from the other Lynx
	STATE_BELOW(s->txBit, 12);
	STATE_BELOW(s->rxStep, 11);
	s->rxHead &= 1;
	STATE_BELOW(s->rxCount, 3);
	STATE_BELOW(s->wireCount, 9);
	for (int i = 0; i < s->wireCount; i++) {
		if (!s->wire[i].bitTicks) {
			s->wire[i].bitTicks = 1;
		}
	}
	STATE_WITHIN(s->line, 0, 512);
	STATE_WITHIN(s->soundLevel[0], -(1 << 24), 1 << 24);
	STATE_WITHIN(s->soundLevel[1], -(1 << 24), 1 << 24);
	for (int i = 0; i < 16; i++) {
		s->pen[i] &= 15;
	}
	bool* const flags[] = { &s->streamOpen, &s->pageMode, &s->txActive, &s->txHeld, &s->txReady, &s->txEmpty,
		&s->txChained, &s->rxNinthIn, &s->rxLinked, &s->rxReady, &s->rxNinth, &s->parityError, &s->framingError,
		&s->rxBreak, &s->overrun, &s->frameDone, &s->mathWarning, &s->mathCarry, &s->unsafe, &s->strobe,
		&s->addressData, &s->eepromClock, &s->eepromDo, &s->eepromWritable };
	for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		STATE_BOOL(*flags[i]);
	}
	m6502Loaded(&s->cpu);
	blipLoaded(&s->blip, l->blip.factor);
	return true;
}

static void loadOne(struct Lynx* l, const struct Lynx* s) {
	struct Jit* jit = l->jit;
	if (jit) {
		jitReloading(jit, l->ram, s->ram, sizeof(l->ram));
	}
	memcpy(l, s, STATE_SIZE);
	l->refreshAt = UINT64_MAX;
	refreshCheck(l);
	if (l->refreshAt < l->timerDue) {
		l->timerDue = l->refreshAt;
	}
	if (jit) {
		jitMemory(jit, ramTop(l), l->pageMode);
	}
}

static bool stateLoad(void* console, const uint8_t* data, size_t size) {
	struct Lynx* l = console;
	if (size != stateSize(l)) {
		return false;
	}
	// Both Lynxes are checked before either is overwritten
	struct Lynx* s = malloc(2 * sizeof(*s));
	if (!s) {
		return false;
	}
	memcpy(&s[0], data, STATE_SIZE);
	bool ok = loaded(&s[0], l);
	if (ok && l->peer) {
		memcpy(&s[1], data + STATE_SIZE, STATE_SIZE);
		ok = loaded(&s[1], l->peer);
	}
	if (ok) {
		loadOne(l, &s[0]);
		if (l->peer) {
			loadOne(l->peer, &s[1]);
			memcpy(l->peer->pixels, data + 2 * STATE_SIZE, sizeof(l->pixels));
		}
	}
	free(s);
	return ok;
}

static uint8_t* memory(void* console, enum AtrMemory which, size_t* size) {
	struct Lynx* l = console;
	if (which == ATR_MEMORY_SAVE) {
		*size = (size_t) 2 << l->eepromBits;
		return (uint8_t*) l->eeprom;
	}
	if (which != ATR_MEMORY_RAM) {
		return NULL;
	}
	*size = sizeof(l->ram);
	return l->ram;
}

const struct AtrCore lynxCore = {
	.system = ATR_LYNX, .name = "Atari Lynx", .create = create, .destroy = destroy, .reset = reset, .run = run,
	.video = video, .audio = audio, .fps = fps, .stateSize = stateSize, .stateSave = stateSave,
	.stateLoad = stateLoad, .memory = memory,
};
