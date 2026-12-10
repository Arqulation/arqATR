/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The 410 program recorder playing a CAS image. A CAS file is chunks: a "baud" chunk sets the
// speed, a "data" chunk is one record (normally 132 bytes: two $55 sync bytes, a control byte, 128
// of data and a checksum) after a gap of so many milliseconds. The tape moves while the PIA's CA2
// line (PACTL) runs the motor; its bits reach POKEY's serial input at the recorded baud, and the
// raw line shows in SKSTAT bit 4, which the OS times to learn the tape's speed.

enum { MACHINE_HZ = 1789772 };

static uint16_t le16(const uint8_t* p) {
	return p[0] | p[1] << 8;
}

bool a8TapeLoad(struct A8* a, const uint8_t* data, size_t size) {
	if (size < 8 || size > A8_FILE_MOST || memcmp(data, "FUJI", 4)) {
		return false;
	}
	a->tape = malloc(size);
	if (!a->tape) {
		return false;
	}
	memcpy(a->tape, data, size);
	a->tapeSize = (uint32_t) size;
	return true;
}

// Finds the next data chunk from the current one on, taking the baud chunks on the way, and
// starts its gap
static bool nextRecord(struct A8* a, uint64_t now) {
	struct A8Tape* t = &a->tapeState;
	while (t->at + 8 <= a->tapeSize) {
		const uint8_t* c = a->tape + t->at;
		uint32_t length = le16(c + 4), aux = le16(c + 6);
		// A chunk that runs past the file's end stops there
		if (length > a->tapeSize - t->at - 8) {
			length = a->tapeSize - t->at - 8;
		}
		if (!memcmp(c, "baud", 4) && aux) {
			t->bitCycles = MACHINE_HZ / aux;
		}
		if (!memcmp(c, "data", 4) && length) {
			t->record = t->at + 8;
			t->recordLength = length;
			t->byte = 0;
			// The gap, then the record's first byte
			t->byteStart = now + (uint64_t) aux * MACHINE_HZ / 1000;
			t->next = t->byteStart + 10u * t->bitCycles;
			t->at += 8 + length;
			return true;
		}
		t->at += 8 + length;
	}
	t->next = UINT64_MAX;
	return false;
}

void a8TapeMotor(struct A8* a, bool on) {
	struct A8Tape* t = &a->tapeState;
	if (!a->tape || on == t->motor) {
		return;
	}
	uint64_t now = a8Now(a);
	if (getenv("ATR_SIO")) {
		fprintf(stderr, "tape motor %d at %llu\n", on, (unsigned long long) now);
	}
	t->motor = on;
	if (on && t->coasting) {
		// Back on before the tape had stopped: it never did
		t->coasting = false;
		return;
	}
	if (on) {
		t->started = true;
		if (!t->bitCycles) {
			t->bitCycles = MACHINE_HZ / 600;
		}
		if (!t->record && !nextRecord(a, now)) {
			return;
		}
		// The tape picks up where it stopped
		t->byteStart += now - t->stoppedAt;
		if (t->next != UINT64_MAX) {
			t->next += now - t->stoppedAt;
		}
	} else if (t->next != UINT64_MAX && now >= t->byteStart && now < t->next) {
		// A byte under way still arrives as the tape slows: the stop counts from its end
		t->coasting = true;
	} else {
		t->stoppedAt = now;
	}
}

void a8TapeTick(struct A8* a) {
	struct A8Tape* t = &a->tapeState;
	if ((!t->motor && !t->coasting) || t->next == UINT64_MAX) {
		return;
	}
	uint64_t now = a8Now(a);
	while ((t->motor || t->coasting) && now >= t->next) {
		uint64_t ended = t->next;
		if (getenv("ATR_SIO") && (t->byte < 4 || t->byte + 2 > t->recordLength)) {
			fprintf(stderr, "tape byte %u = %02X at %llu, irqen %02X\n", t->byte, a->tape[t->record + t->byte],
				(unsigned long long) t->next, a->pokey.irqen);
		}
		if (!t->dropped) {
			pokeySerialIn(&a->pokey, a->tape[t->record + t->byte]);
		}
		t->dropped = false;
		t->byte++;
		if (t->byte < t->recordLength) {
			t->byteStart = t->next;
			t->next = t->byteStart + 10u * t->bitCycles;
		} else if (!nextRecord(a, t->next)) {
			t->coasting = false;
			break;
		}
		if (t->coasting) {
			// The tape has stopped, just after that byte
			t->coasting = false;
			t->stoppedAt = ended;
		}
	}
}

bool a8TapeLine(const struct A8* a) {
	const struct A8Tape* t = &a->tapeState;
	if (!a->tape || (!t->motor && !t->coasting) || t->next == UINT64_MAX) {
		return true;
	}
	uint64_t now = a8Now(a);
	if (now < t->byteStart) {
		// In a gap: the line rests at mark
		return true;
	}
	unsigned bit = (unsigned) ((now - t->byteStart) / t->bitCycles);
	if (bit == 0) {
		return false;
	}
	if (bit >= 9) {
		return true;
	}
	return a->tape[t->record + t->byte] >> (bit - 1) & 1;
}

void a8TapeReceiverReset(struct A8* a) {
	struct A8Tape* t = &a->tapeState;
	if (getenv("ATR_SIO")) {
		fprintf(stderr, "SKCTL %02X at %llu, byte %u of record at %u, started %d\n", a->pokey.skctl,
			(unsigned long long) a8Now(a), t->byte, t->record, a8Now(a) >= t->byteStart);
	}
	if (t->motor && t->next != UINT64_MAX && a8Now(a) >= t->byteStart) {
		t->dropped = true;
	}
}
