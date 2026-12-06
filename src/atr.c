/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "atr.h"

#include <ctype.h>
#include <string.h>

enum AtrMode atrMode = ATR_EXACT;

static bool hasExtension(const char* name, const char* extension) {
	const char* dot = name ? strrchr(name, '.') : NULL;
	if (!dot) {
		return false;
	}
	for (dot++; *dot && *extension; dot++, extension++) {
		if (tolower((unsigned char) *dot) != *extension) {
			return false;
		}
	}
	return !*dot && !*extension;
}

const struct AtrCore* atrCoreFor(const uint8_t* data, size_t size, const char* name) {
	// What the file says it is comes first: an .a78 or .lnx header
	if (size >= 128 && !memcmp(data + 1, "ATARI7800", 9)) {
		return &a78Core;
	}
	if (size >= 64 && !memcmp(data, "LYNX", 4)) {
		return &lynxCore;
	}
	if (hasExtension(name, "a78")) {
		return &a78Core;
	}
	if (hasExtension(name, "lnx") || hasExtension(name, "lyx") || hasExtension(name, "o") || hasExtension(name, "bll")) {
		return &lynxCore;
	}
	if (hasExtension(name, "a52")) {
		return &a52Core;
	}
	// The 8-bit computers: disk images, CAR cartridges
	if ((size >= 16 && data[0] == 0x96 && data[1] == 0x02) || (size >= 16 && !memcmp(data, "AT8X", 4))
		|| (size >= 16 && !memcmp(data, "CART", 4)) || (size >= 8 && !memcmp(data, "FUJI", 4))) {
		return &a8Core;
	}
	if (hasExtension(name, "atr") || hasExtension(name, "atx") || hasExtension(name, "xfd") || hasExtension(name, "car")
		|| hasExtension(name, "xex") || hasExtension(name, "cas")) {
		return &a8Core;
	}
	// A bare 7800 image ends with its cartridge signature: $FFF9's low nibble 3 or 7, its high one where
	// the ROM starts. No 2600 image in No-Intro's set has that at that size.
	// An Activision board (Double Dragon, Rampage) has its last bank 8K before the end.
	if (hasExtension(name, "bin") && size >= 0x4000 && size % 0x1000 == 0) {
		size_t at = (data[size - 7] & 0x0B) == 3 && data[size - 7] >> 4 >= 4 ? size - 7
			: size == 0x20000 ? 0x1E000 - 7 : 0;
		if (at && (data[at] & 0x0B) == 3 && data[at] >> 4 >= 4) {
			return &a78Core;
		}
	}
	if (hasExtension(name, "a26") || hasExtension(name, "bin") || hasExtension(name, "rom")
		|| hasExtension(name, "elf") || hasExtension(name, "ace") || hasExtension(name, "cdf")) {
		return &a26Core;
	}
	return NULL;
}
