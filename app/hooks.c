/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What arqATR adds to the shared app (app-hooks.h has what each hook is for).

#include "app-hooks.h"
#include "rc_consoles.h"

#include <string.h>
#include <strings.h>

static bool extensionIs(const char* const* names) {
	const char* dot = strrchr(app.gamePath, '.');
	for (; dot && *names; ++names) {
		if (!strcasecmp(dot + 1, *names)) {
			return true;
		}
	}
	return false;
}

// The console a game is for by its header, else its file's extension. The 8-bit computers have no
// achievements, nor a game in an archive whose name says nothing.
static uint32_t cheevosConsole(const uint8_t* data, size_t size) {
	static const char* const lynx[] = { "lnx", "lyx", "o", "bll", NULL };
	static const char* const a7800[] = { "a78", NULL };
	static const char* const a5200[] = { "a52", NULL };
	static const char* const a2600[] = { "a26", "bin", NULL };
	if (size >= 10 && !memcmp(data + 1, "ATARI7800", 9)) {
		return RC_CONSOLE_ATARI_7800;
	}
	if ((size >= 4 && !memcmp(data, "LYNX", 4)) || extensionIs(lynx)) {
		return RC_CONSOLE_ATARI_LYNX;
	}
	if (extensionIs(a7800)) {
		return RC_CONSOLE_ATARI_7800;
	}
	if (extensionIs(a5200)) {
		return RC_CONSOLE_ATARI_5200;
	}
	if (extensionIs(a2600) && size <= 64 * 1024) {
		return RC_CONSOLE_ATARI_2600;
	}
	return RC_CONSOLE_UNKNOWN;
}

const struct AppHooks appHooks = {
	.cheevosConsole = cheevosConsole,
	.discMenu = "Disks",
	.disc = "Disk",
};
