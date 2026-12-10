/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_ATR_SAVEKEY_H
#define ARQ_ATR_SAVEKEY_H

#include <stdbool.h>
#include <stdint.h>

// The SaveKey (and the AtariVox's memory): a 24LC256, 32K of EEPROM on the I2C bus, plugged into
// the second joystick port. The console drives the clock and data lines through the port; the
// chip pulls the data line low to answer.

enum { SAVEKEY_SIZE = 32768 };

struct SaveKey {
	uint8_t data[SAVEKEY_SIZE];
	uint8_t state;
	// The data line as the console drives it and as the chip does, and the clock
	bool consoleData, keyData, clock;
	// The bits of the byte coming in or going out, the bytes of a write so far and where it goes
	uint32_t bits;
	uint32_t count;
	uint16_t address;
	uint8_t packet[128];
	// A write takes 5 ms, in which the chip answers no one: that time in the console's CPU cycles,
	// and the cycle the write started
	uint32_t writeCycles;
	bool busy;
	uint64_t busySince;
};

// Erased (all $FF) and idle
void saveKeyInit(struct SaveKey* k, uint32_t writeCycles);
// A SaveKey from a save state, brought into range; its write time is the console's
void saveKeyLoaded(struct SaveKey* k, uint32_t writeCycles);
// The lines as the console leaves them after a write to its port, at a CPU cycle
void saveKeyLines(struct SaveKey* k, bool clock, bool data, uint64_t cycle);
// Whether the chip leaves the data line high
static inline bool saveKeyData(const struct SaveKey* k) {
	return k->keyData;
}

#endif
