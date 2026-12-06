/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_POKEY_H
#define ARQ_ATR_POKEY_H

#include <stdbool.h>
#include <stdint.h>

// POKEY: four sound channels clocked from the 1.79 MHz machine cycle through dividers and
// polynomial counters, eight pot inputs, a keyboard scanner, timers with interrupts and the random
// number register. The 5200 has one; some 7800 cartridges carry one for sound.

struct Pokey {
	uint8_t audf[4], audc[4], audctl, skctl, irqen, irqst;
	// The polynomial counters' shift registers
	uint32_t poly17;
	uint16_t poly9;
	uint8_t poly5, poly4;
	// Cycles since init mode began (counting to 16)
	uint8_t shutOff;
	// The 64 kHz and 15 kHz dividers, and each channel's counter and output flip-flops
	uint8_t div64, div15;
	int32_t counter[4];
	// Cycles until each counter's borrow (0 none); AUDF as the reload sees it, and the cycles
	// until a write reaches it; STIMER's progress
	uint8_t borrow[4], audfNow[4], audfWait[4], resetWait, resetStage;
	// Cycles until two-tone mode restarts timers 1 and 2 (0 none)
	uint8_t twoTone;
	bool output[4], highpass[2];
	// The pots: the console gives each one's position as the scan line count it stops at (0-228)
	uint8_t pot[8], potCount[8], allpot;
	bool scanning;
	uint16_t scanCycles;
	// The keyboard: the console sets the code and whether a key is down (and shift, break)
	uint8_t kbcode;
	bool keyDown, shiftDown;
	uint8_t serin;
	// A byte arrived while the last one's interrupt was still waiting (SKSTAT bit 5, until SKRES)
	bool serOverrun;
	// Cycles until the serial output register empties, 0 when idle (the consoles)
	uint16_t serial;
	// The computers' serial output: SEROUT, whether a byte waits there, the shift register, the
	// bits left to shift (0 idle), the transmit clock's phase and cycles until its tick
	uint8_t serout, serShift, serCount, serTick;
	bool serValid, serPhase;
	// The serial output line's level (mark true)
	bool serLine;
	// Time a byte out at the baud rate channels 3 and 4 set (the computers' serial bus); otherwise
	// a short fixed time, which is what 5200 and 7800 games use the interrupt for
	bool serialBaud;
	// The mixed output, 0 to 60
	int level;
	// Cycles to come in which nothing but the generators, the dividers and the counters' counting
	// can change (pokeyQuiet), and the counting owed meanwhile: cycles, and those the 64 kHz or 15 kHz
	// clock ticked on
	uint16_t quiet;
	uint16_t owedCycles, owedBase;
};

// The generators' and dividers' cycle, which a quiet one is besides the counting it owes
static inline void pokeyQuietCycle(struct Pokey* p) {
	p->quiet--;
	p->owedCycles++;
	if ((p->skctl & 3) == 0) {
		return;
	}
	p->poly4 = p->poly4 >> 1 | ((p->poly4 ^ p->poly4 >> 1) & 1) << 3;
	p->poly5 = p->poly5 >> 1 | ((p->poly5 ^ p->poly5 >> 2) & 1) << 4;
	p->poly9 = (p->poly9 >> 1) + (~((p->poly9 << 8) ^ (p->poly9 << 3)) & 0x100);
	p->poly17 = (p->poly17 >> 1) + (~((p->poly17 << 16) ^ (p->poly17 << 11)) & 0x10000);
	if (++p->div64 >= 28) {
		p->div64 = 0;
	}
	if (++p->div15 >= 114) {
		p->div15 = 0;
	}
	p->owedBase += (p->audctl & 0x01) ? !p->div15 : !p->div64;
}

void pokeyReset(struct Pokey* p);
void pokeyFullCycle(struct Pokey* p);
// One machine cycle
static inline void pokeyClock(struct Pokey* p) {
	if (p->quiet) {
		pokeyQuietCycle(p);
	} else {
		pokeyFullCycle(p);
	}
}
uint8_t pokeyRead(struct Pokey* p, uint16_t address);
void pokeyWrite(struct Pokey* p, uint16_t address, uint8_t value);
// A key going down (with its code) or up; a key press raises the keyboard interrupt
void pokeyKey(struct Pokey* p, bool down, uint8_t code);
void pokeyBreak(struct Pokey* p);
// A byte arriving on the serial input: SERIN holds it and the input interrupt is raised
void pokeySerialIn(struct Pokey* p, uint8_t byte);
static inline bool pokeyIrq(const struct Pokey* p) {
	return (uint8_t) ~p->irqst & p->irqen;
}

#endif
