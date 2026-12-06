/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a8.h"

// The computers' cartridges. A bare image is told by its size: 8K at $A000 and 16K at $8000 are
// Atari's own boards, and anything from 32K up the XEGS board, whose 8K at $8000 is switched by a
// write to $D500 and whose last 8K stays at $A000. A CAR file's header names its board; SIC!
// (128K to 512K of flash in 16K banks) is only known that way.

enum A8Cart a8CartDetect(const uint8_t* rom, size_t size) {
	(void) rom;
	if (size == 0x800 || size == 0x1000 || size == 0x2000) {
		return A8_CART_8K;
	}
	if (size == 0x4000) {
		return A8_CART_16K;
	}
	if (size >= 0x8000 && size <= 0x100000 && !(size & (size - 1))) {
		return A8_CART_XEGS;
	}
	return A8_CART_NONE;
}

bool a8CartRead(struct A8* a, uint16_t address, uint8_t* value) {
	if (a->cartOff || !a->romSize) {
		return false;
	}
	uint32_t size = a->romSize;
	switch (a->cartKind) {
	case A8_CART_8K:
		if (address < 0xA000) {
			return false;
		}
		*value = a->rom[(address - 0xA000) % size];
		return true;
	case A8_CART_16K:
		*value = a->rom[address - 0x8000];
		return true;
	case A8_CART_XEGS:
	case A8_CART_XEGS_SWITCH: {
		uint32_t banks = size / 0x2000;
		uint32_t bank = address < 0xA000 ? a->cartBank % banks : banks - 1;
		*value = a->rom[bank * 0x2000 + (address & 0x1FFF)];
		return true;
	}
	case A8_CART_SIC: {
		// SIC!'s register: the 16K bank, $8000-$9FFF on (bit 5), $A000-$BFFF off (bit 6)
		uint8_t state = a->cartBank;
		if (address < 0xA000 ? !(state & 0x20) : (state & 0x40)) {
			return false;
		}
		uint32_t banks = size / 0x4000;
		*value = a->rom[(state & 0x1F) % banks * 0x4000 + (address - 0x8000)];
		return true;
	}
	default:
		return false;
	}
}

bool a8CartPage(const struct A8* a, uint16_t address, const uint8_t** at) {
	if (a->cartOff || !a->romSize) {
		return false;
	}
	uint32_t size = a->romSize;
	*at = NULL;
	switch (a->cartKind) {
	case A8_CART_8K:
		if (address < 0xA000) {
			return false;
		}
		if (!(size & 0xFF)) {
			*at = &a->rom[(address - 0xA000u) % size];
		}
		return true;
	case A8_CART_16K:
		*at = &a->rom[address - 0x8000];
		return true;
	case A8_CART_XEGS:
	case A8_CART_XEGS_SWITCH: {
		uint32_t banks = size / 0x2000;
		uint32_t bank = address < 0xA000 ? a->cartBank % banks : banks - 1;
		*at = &a->rom[bank * 0x2000 + (address & 0x1FFF)];
		return true;
	}
	case A8_CART_SIC: {
		uint8_t state = a->cartBank;
		if (address < 0xA000 ? !(state & 0x20) : (state & 0x40)) {
			return false;
		}
		*at = &a->rom[(state & 0x1F) % (size / 0x4000) * 0x4000 + (address - 0x8000)];
		return true;
	}
	default:
		return false;
	}
}

uint8_t a8CartControlRead(struct A8* a, uint16_t address) {
	if (a->cartKind == A8_CART_SIC && (address & 0xE0) == 0) {
		return a->cartBank;
	}
	return 0xFF;
}

void a8CartControl(struct A8* a, uint16_t address, uint8_t value) {
	switch (a->cartKind) {
	case A8_CART_XEGS:
		a->cartBank = value;
		break;
	case A8_CART_SIC:
		if ((address & 0xE0) == 0) {
			a->cartBank = value;
		}
		break;
	case A8_CART_XEGS_SWITCH:
		// Bit 7 takes the cartridge away, leaving RAM
		a->cartBank = value & 0x7F;
		a->cartOff = value & 0x80;
		break;
	default:
		break;
	}
}
