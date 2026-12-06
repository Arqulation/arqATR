/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "pokey.h"

#include <stdlib.h>
#include <string.h>

enum { AUDCTL_POLY9 = 0x80, AUDCTL_CH1_FAST = 0x40, AUDCTL_CH3_FAST = 0x20, AUDCTL_JOIN_12 = 0x10,
	AUDCTL_JOIN_34 = 0x08, AUDCTL_HP1 = 0x04, AUDCTL_HP2 = 0x02, AUDCTL_15KHZ = 0x01 };

static bool polyTables(void);

void pokeyReset(struct Pokey* p) {
	if (!polyTables()) {
		abort();
	}
	uint8_t pot[8];
	memcpy(pot, p->pot, sizeof(pot));
	memset(p, 0, sizeof(*p));
	memcpy(p->pot, pot, sizeof(pot));
	p->poly17 = 0x1FFFF;
	p->poly9 = 0x1FF;
	p->poly5 = 0x1F;
	p->poly4 = 0x0F;
	p->irqst = 0xFF;
	p->serLine = true;
	p->skctl = 3;
	p->allpot = 0xFF;
}

static void mix(struct Pokey* p) {
	int level = 0;
	for (int i = 0; i < 4; i++) {
		bool on = p->output[i];
		if (i < 2 && (p->audctl & (i ? AUDCTL_HP2 : AUDCTL_HP1))) {
			on ^= p->highpass[i];
		}
		if ((p->audc[i] & 0x10) || on) {
			level += p->audc[i] & 15;
		}
	}
	p->level = level;
}

// A channel's counter ran out: its output takes the next state its distortion allows, and it may
// raise a timer interrupt or latch a high-pass filter
static void pulse(struct Pokey* p, int i) {
	uint8_t c = p->audc[i];
	if ((c & 0x80) || (p->poly5 & 1)) {
		if (c & 0x20) {
			p->output[i] = !p->output[i];
		} else if (c & 0x40) {
			p->output[i] = p->poly4 & 1;
		} else {
			p->output[i] = p->audctl & AUDCTL_POLY9 ? p->poly9 & 1 : p->poly17 >> 8 & 1;
		}
	}
	if (i == 2) {
		p->highpass[0] = p->output[0];
	} else if (i == 3) {
		p->highpass[1] = p->output[1];
	}
	static const uint8_t irq[4] = { 0x01, 0x02, 0x00, 0x04 };
	if (irq[i] & p->irqen) {
		p->irqst &= ~irq[i];
	}
}

// The 9- and 17-bit generators are XNOR shift registers, cleared on leaving init mode; RANDOM reads
// the 17-bit one's bits 8-15 (or the 9-bit one's 0-7) inverted (after Altirra, which checked it
// against the console)
static void stepPolys(struct Pokey* p) {
	p->poly4 = p->poly4 >> 1 | ((p->poly4 ^ p->poly4 >> 1) & 1) << 3;
	p->poly5 = p->poly5 >> 1 | ((p->poly5 ^ p->poly5 >> 2) & 1) << 4;
	p->poly9 = (p->poly9 >> 1) + (~((p->poly9 << 8) ^ (p->poly9 << 3)) & 0x100);
	p->poly17 = (p->poly17 >> 1) + (~((p->poly17 << 16) ^ (p->poly17 << 11)) & 0x10000);
}

// The serial output line: the start bit (space), the data bits low first, then mark
static void serialLine(struct Pokey* p) {
	p->serLine = p->serCount > 9 ? false : p->serCount > 1 ? p->serShift >> (9 - p->serCount) & 1 : true;
}

// The serial output shifter's clock: once the ten bits of a byte are out, SEROUT's byte (if one
// waits) goes into the shift register, raising output needed and leaving transmission busy; with
// none waiting, transmission is complete (after Altirra)
static void serialOutTick(struct Pokey* p) {
	if (--p->serCount) {
		serialLine(p);
		return;
	}
	if (p->serValid) {
		p->serCount = 10;
		p->serShift = p->serout;
		p->serValid = false;
		p->irqst |= 0x08;
		if (p->irqen & 0x10) {
			p->irqst &= ~0x10;
		}
	} else {
		p->irqst &= ~0x08;
	}
	serialLine(p);
}

// Whether a channel's counter counts on the machine cycle (else on the 64 kHz or 15 kHz clock),
// and whether it counts by itself at all: the high one of a joined pair counts the low one's
// borrows, and asynchronous receive holds channels 3 and 4
static bool fastChannel(const struct Pokey* p, int i) {
	return i == 0 ? p->audctl & AUDCTL_CH1_FAST : i == 2 ? p->audctl & AUDCTL_CH3_FAST : false;
}

static bool counting(const struct Pokey* p, int i) {
	bool joinedHigh = (i & 1) && (p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34));
	return !joinedHigh && !(i >= 2 && (p->skctl & 0x10));
}

// The generators' sequences, each state's place in its own, for jumping a generator on by many
// steps: all four have every state in one cycle but the one they stick at (all ones for the 9- and
// 17-bit ones, which are XNOR; zero for the 4- and 5-bit ones)
enum { POLY17 = (1 << 17) - 1, POLY9 = (1 << 9) - 1, POLY5 = 31, POLY4 = 15, STUCK = 0xFFFFFFFF };

static uint32_t* poly17Seq;
static uint32_t* poly17At;
static uint32_t poly9Seq[POLY9], poly9At[512], poly5Seq[POLY5], poly5At[32], poly4Seq[POLY4], poly4At[16];

static uint32_t step17(uint32_t v) {
	return (v >> 1) + (~((v << 16) ^ (v << 11)) & 0x10000);
}

static uint32_t step9(uint32_t v) {
	return (v >> 1) + (~((v << 8) ^ (v << 3)) & 0x100);
}

static uint32_t step5(uint32_t v) {
	return v >> 1 | ((v ^ v >> 2) & 1) << 4;
}

static uint32_t step4(uint32_t v) {
	return v >> 1 | ((v ^ v >> 1) & 1) << 3;
}

static void polyTable(uint32_t (*step)(uint32_t), uint32_t start, uint32_t period, uint32_t* seq, uint32_t* at, uint32_t states) {
	for (uint32_t i = 0; i < states; i++) {
		at[i] = STUCK;
	}
	uint32_t v = start;
	for (uint32_t i = 0; i < period; i++) {
		seq[i] = v;
		at[v] = i;
		v = step(v);
	}
}

static bool polyTables(void) {
	if (poly17Seq) {
		return true;
	}
	uint32_t* seq = malloc(POLY17 * sizeof(uint32_t));
	uint32_t* at = malloc((POLY17 + 1) * sizeof(uint32_t));
	if (!seq || !at) {
		free(seq);
		free(at);
		return false;
	}
	polyTable(step17, 0, POLY17, seq, at, POLY17 + 1);
	polyTable(step9, 0, POLY9, poly9Seq, poly9At, POLY9 + 1);
	polyTable(step5, 1, POLY5, poly5Seq, poly5At, POLY5 + 1);
	polyTable(step4, 1, POLY4, poly4Seq, poly4At, POLY4 + 1);
	poly17At = at;
	poly17Seq = seq;
	return true;
}

static uint32_t jump(uint32_t v, uint32_t steps, const uint32_t* seq, const uint32_t* at, uint32_t period) {
	uint32_t i = at[v];
	return i == STUCK ? v : seq[(i + steps % period) % period];
}

// The counting owed for the quiet cycles gone by; a counter waiting out its borrow doesn't count,
// and every wait that was under way is that many cycles shorter
static void pay(struct Pokey* p) {
	if (!p->owedCycles) {
		return;
	}
	uint32_t const cycles = p->owedCycles;
	uint32_t base = 0;
	if (p->skctl & 3) {
		p->poly17 = jump(p->poly17, cycles, poly17Seq, poly17At, POLY17);
		p->poly9 = (uint16_t) jump(p->poly9, cycles, poly9Seq, poly9At, POLY9);
		p->poly5 = (uint8_t) jump(p->poly5, cycles, poly5Seq, poly5At, POLY5);
		p->poly4 = (uint8_t) jump(p->poly4, cycles, poly4Seq, poly4At, POLY4);
		uint32_t const d64 = p->div64 + cycles, d15 = p->div15 + cycles;
		base = p->audctl & AUDCTL_15KHZ ? d15 / 114 : d64 / 28;
		p->div64 = (uint8_t) (d64 % 28);
		p->div15 = (uint8_t) (d15 % 114);
	}
	uint8_t const owed = (uint8_t) (cycles < 255 ? cycles : 255);
	for (int i = 0; i < 4; i++) {
		if (p->borrow[i]) {
			p->borrow[i] -= owed;
		} else if (counting(p, i)) {
			p->counter[i] -= fastChannel(p, i) ? (int32_t) cycles : (int32_t) base;
		}
		if (p->audfWait[i]) {
			p->audfWait[i] -= owed;
		}
	}
	if (p->serTick) {
		p->serTick -= owed;
	}
	if (p->twoTone) {
		p->twoTone -= owed;
	}
	if (p->resetWait) {
		p->resetWait -= owed;
	}
	if (p->scanning) {
		p->scanCycles += p->owedCycles;
	}
	if (p->serial) {
		p->serial -= p->owedCycles;
	}
	p->owedCycles = 0;
}

// The cycles to come before a counter runs out or a wait under way ends: those run quiet, the
// counting owed
static uint16_t quietCycles(const struct Pokey* p) {
	if ((p->skctl & 3) == 0 && p->shutOff < 16) {
		return 0;
	}
	uint32_t quiet = 65535;
	uint8_t const waits[3] = { p->serTick, p->twoTone, p->resetWait };
	for (int i = 0; i < 3; i++) {
		if (waits[i]) {
			quiet = waits[i] - 1u < quiet ? waits[i] - 1u : quiet;
		}
	}
	for (int i = 0; i < 4; i++) {
		if (p->audfWait[i]) {
			quiet = p->audfWait[i] - 1u < quiet ? p->audfWait[i] - 1u : quiet;
		}
		if (p->borrow[i]) {
			quiet = p->borrow[i] - 1u < quiet ? p->borrow[i] - 1u : quiet;
			continue;
		}
		if (!counting(p, i)) {
			continue;
		}
		uint32_t left = p->counter[i] > 0 ? (uint32_t) p->counter[i] - 1 : 0;
		uint32_t cycles;
		if (fastChannel(p, i)) {
			cycles = left;
		} else if ((p->skctl & 3) == 0) {
			continue;
		} else {
			// The base clock's next tick, and those after it, a period apart
			uint32_t period = p->audctl & AUDCTL_15KHZ ? 114 : 28;
			uint32_t next = period - (p->audctl & AUDCTL_15KHZ ? p->div15 : p->div64);
			cycles = next - 1 + period * left;
		}
		quiet = cycles < quiet ? cycles : quiet;
	}
	if (p->scanning) {
		uint32_t period = p->skctl & 4 ? 1 : 114;
		uint32_t cycles = period - 1 - p->scanCycles;
		quiet = cycles < quiet ? cycles : quiet;
	}
	if (p->serial) {
		quiet = p->serial - 1u < quiet ? p->serial - 1u : quiet;
	}
	return (uint16_t) quiet;
}

void pokeyFullCycle(struct Pokey* p) {
	pay(p);
	bool base = false;
	if ((p->skctl & 3) == 0) {
		// Init mode: the 64 kHz and 15 kHz clocks stop (the 1.79 MHz timers run on), and the
		// generators shift on for the few cycles it takes the reset to reach them (RANDOM fills
		// with ones meanwhile)
		if (p->shutOff < 16) {
			p->shutOff++;
			stepPolys(p);
		}
	} else {
		stepPolys(p);
		if (++p->div64 >= 28) {
			p->div64 = 0;
		}
		if (++p->div15 >= 114) {
			p->div15 = 0;
		}
		base = p->audctl & AUDCTL_15KHZ ? !p->div15 : !p->div64;
	}
	bool changed = false;
	if (p->serTick && !--p->serTick) {
		serialOutTick(p);
	}
	// AUDF writes reach the counters' reload two cycles on
	for (int i = 0; i < 4; i++) {
		if (p->audfWait[i] && !--p->audfWait[i]) {
			p->audfNow[i] = p->audf[i];
		}
	}
	// The timers (after Altirra's model): a counter that runs out borrows three cycles later,
	// which pulses the channel and reloads it with AUDF+1. Joined, the low channel's borrow
	// clocks the high one and the low one runs on round its 256; the high one's borrow reloads
	// both.
	// Two-tone mode: two cycles after timer 1's borrow (while the serial output is a mark) or
	// timer 2's, both restart, taking over a borrow due then
	uint8_t reloaded = 0;
	if (p->twoTone && !--p->twoTone) {
		for (int i = 0; i < 2; i++) {
			p->counter[i] = p->audfNow[i] + 1;
			p->borrow[i] = 0;
		}
		reloaded = 3;
	}
	// (High channels first, so a borrow a low one starts in the high one waits its three cycles)
	for (int i = 3; i >= 0; i--) {
		if (!p->borrow[i] || --p->borrow[i]) {
			continue;
		}
		reloaded |= 1 << i;
		pulse(p, i);
		if (p->serialBaud) {
			// The transmit clock: timer 2's borrows (SKCTL $60) or timer 4's ($20, $40); every
			// second one shifts the output two cycles later
			uint8_t clock = p->skctl & 0x60;
			if ((i == 1 && clock == 0x60) || (i == 3 && (clock == 0x20 || clock == 0x40))) {
				p->serPhase = !p->serPhase;
				if (p->serPhase && p->serCount) {
					p->serTick = 2;
				}
			}
		}
		if ((p->skctl & 8) && (i == 1 || (i == 0 && p->serLine && !(p->skctl & 0x80)))) {
			p->twoTone = 2;
		}
		changed = true;
		bool joined = p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34);
		if (joined && !(i & 1)) {
			bool fast = p->audctl & (i ? AUDCTL_CH3_FAST : AUDCTL_CH1_FAST);
			p->counter[i] = fast ? 253 : 256;
			if (!p->borrow[i + 1] && --p->counter[i + 1] <= 0) {
				p->borrow[i + 1] = 3;
			}
		} else {
			p->counter[i] = p->audfNow[i] + 1;
			if (joined) {
				p->counter[i - 1] = p->audfNow[i - 1] + 1;
				p->borrow[i - 1] = 0;
				reloaded |= 1 << (i - 1);
			}
		}
	}
	if (p->skctl & 0x10) {
		// Asynchronous receive: timers 3 and 4 wait, reloaded, for a byte's start bit (which
		// the serial input here doesn't give them)
		for (int i = 2; i < 4; i++) {
			p->counter[i] = p->audfNow[i] + 1;
			p->borrow[i] = 0;
		}
		reloaded |= 0x0C;
	}
	for (int i = 0; i < 4; i++) {
		bool joinedHigh = (i & 1) && (p->audctl & (i < 2 ? AUDCTL_JOIN_12 : AUDCTL_JOIN_34));
		bool fast = i == 0 ? p->audctl & AUDCTL_CH1_FAST : i == 2 ? p->audctl & AUDCTL_CH3_FAST : false;
		if (joinedHigh || p->borrow[i] || !(fast || base) || (reloaded >> i & 1)) {
			continue;
		}
		if (--p->counter[i] <= 0) {
			p->borrow[i] = 3;
		}
	}
	// STIMER: three cycles on the borrows under way are dropped, and a cycle later every
	// counter reloads
	if (p->resetWait && !--p->resetWait) {
		if (p->resetStage == 0) {
			memset(p->borrow, 0, sizeof(p->borrow));
			p->resetStage = 1;
			p->resetWait = 1;
		} else {
			for (int i = 0; i < 4; i++) {
				p->counter[i] = p->audfNow[i] + 1;
				p->borrow[i] = 0;
			}
		}
	}
	if (changed) {
		mix(p);
	}
	if (p->scanning && ++p->scanCycles >= (p->skctl & 4 ? 1 : 114)) {
		// The pot counters count scan lines (or cycles, in the fast scan) until each capacitor
		// has charged
		p->scanCycles = 0;
		bool any = false;
		for (int i = 0; i < 8; i++) {
			if (p->allpot >> i & 1) {
				if (p->potCount[i] >= p->pot[i] || p->potCount[i] >= 228) {
					p->allpot &= ~(1 << i);
				} else {
					p->potCount[i]++;
					any = true;
				}
			}
		}
		p->scanning = any;
	}
	if (p->serial && !--p->serial) {
		// The byte has gone out: output needed, then transmission complete
		if (p->irqen & 0x10) {
			p->irqst &= ~0x10;
		}
		p->irqst &= ~0x08;
	}
	p->quiet = quietCycles(p);
}

uint8_t pokeyRead(struct Pokey* p, uint16_t address) {
	pay(p);
	switch (address & 15) {
	case 8:
		return p->allpot;
	case 9:
		return p->kbcode;
	case 10: {
		// RANDOM: the generator's bits inverted; in init mode ones fill it from the top a cycle
		// at a time, from two cycles in
		uint8_t fill = 0;
		if (!(p->skctl & 3)) {
			if (p->shutOff > 10) {
				return 0xFF;
			}
			fill = (uint8_t) (0xFFE00 >> p->shutOff);
		}
		return (uint8_t) ~(p->audctl & AUDCTL_POLY9 ? p->poly9 : p->poly17 >> 8) | fill;
	}
	case 13:
		return p->serin;
	case 14:
		// With an interrupt disabled its status bit reads set, bar transmission complete
		return p->irqst | (uint8_t) ~(p->irqen | 0x08);
	case 15:
		return 0xD3 | (p->serOverrun ? 0 : 0x20) | (p->keyDown ? 0 : 4) | (p->shiftDown ? 0 : 8);
	default:
		return address & 8 ? 0xFF : p->potCount[address & 7];
	}
}

void pokeyWrite(struct Pokey* p, uint16_t address, uint8_t value) {
	pay(p);
	p->quiet = 0;
	switch (address & 15) {
	case 0:
	case 2:
	case 4:
	case 6:
		p->audf[(address & 15) >> 1] = value;
		p->audfWait[(address & 15) >> 1] = 2;
		break;
	case 1:
	case 3:
	case 5:
	case 7:
		p->audc[(address & 15) >> 1] = value;
		mix(p);
		break;
	case 8:
		p->audctl = value;
		mix(p);
		break;
	case 9:
		// STIMER: every counter restarts, four cycles on
		p->resetWait = 3;
		p->resetStage = 0;
		break;
	case 10:
		// SKRES: the serial and keyboard error bits clear
		p->serOverrun = false;
		break;
	case 11:
		// POTGO: the capacitors are dumped and the scan starts
		memset(p->potCount, 0, sizeof(p->potCount));
		p->allpot = 0xFF;
		p->scanning = true;
		p->scanCycles = 0;
		break;
	case 13:
		if (p->serialBaud) {
			// The byte waits in SEROUT for the shifter's next clock
			p->serout = value;
			if (!p->serCount) {
				p->serCount = 1;
			}
			p->serValid = true;
			break;
		}
		// A byte to send: games use the interrupts it brings as timers
		if (p->serialBaud) {
			// Ten bits, each two of channel 4's periods (channels 3 and 4 joined for the bus's
			// 19200 baud)
			uint32_t base = p->audctl & AUDCTL_15KHZ ? 114 : 28, period;
			if (p->audctl & AUDCTL_JOIN_34) {
				uint32_t n = p->audf[2] | p->audf[3] << 8;
				period = p->audctl & AUDCTL_CH3_FAST ? n + 7 : (n + 1) * base;
			} else {
				period = (p->audf[3] + 1u) * base;
			}
			uint32_t cycles = 20 * period;
			p->serial = (uint16_t) (cycles > 65535 ? 65535 : cycles);
		} else {
			p->serial = 10 * 28 * (p->audf[3] + 1);
		}
		p->irqst |= 0x18;
		break;
	case 14:
		p->irqen = value;
		// Disabling an interrupt clears its status
		p->irqst |= (uint8_t) ~value & 0xF7;
		break;
	case 15:
		if (((value ^ p->skctl) & 0x70) && !(value & 0x70)) {
			// Clock mode 000 resets the transmit clock's phase
			p->serPhase = false;
		}
		if (!(value & 3) && (p->skctl & 3)) {
			// Into init mode: the serial output stops, its byte waiting is dropped and it
			// reads complete (the output line holds its level)
			p->shutOff = 0;
			p->serCount = 0;
			p->serShift = 0;
			p->serTick = 0;
			if (p->serialBaud) {
				p->serValid = false;
				p->irqst &= ~0x08;
			}
		} else if ((value & 3) && !(p->skctl & 3)) {
			// Out of it: the generators start from zero, and the 64 kHz and 15 kHz clocks tick
			// 22 and 81 cycles on
			p->poly9 = p->poly17 = 0;
			p->div64 = 28 - 22;
			p->div15 = 114 - 81;
		}
		p->skctl = value;
		break;
	}
}

void pokeyKey(struct Pokey* p, bool down, uint8_t code) {
	if (down && !p->keyDown) {
		p->kbcode = code;
		if (p->irqen & 0x40) {
			p->irqst &= ~0x40;
		}
	}
	p->keyDown = down;
}

void pokeyBreak(struct Pokey* p) {
	if (p->irqen & 0x80) {
		p->irqst &= ~0x80;
	}
}

void pokeySerialIn(struct Pokey* p, uint8_t byte) {
	p->serin = byte;
	if ((p->irqen & 0x20) && !(p->irqst & 0x20)) {
		p->serOverrun = true;
	}
	if (p->irqen & 0x20) {
		p->irqst &= ~0x20;
	}
}
