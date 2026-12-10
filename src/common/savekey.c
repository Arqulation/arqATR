/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "savekey.h"
#include "state.h"

#include <string.h>

// The bus as the 24LC256 data sheet has it, with the chip's control byte $A0 (write) or $A1
// (read): a start (data falling while the clock is high), eight bits each read as the clock falls,
// the receiver's acknowledgement (data held low) on the ninth, and a stop (data rising while the
// clock is high). A write sends two address bytes, then up to a 64-byte page of data, which is
// written at the stop; a read sends bytes from the address on until the console doesn't
// acknowledge one.

enum { IDLE, BYTE_IN, ACKNOWLEDGE, BYTE_OUT, WAIT_ACK };
enum { PAGE = 64 };

void saveKeyInit(struct SaveKey* k, uint32_t writeCycles) {
	memset(k, 0, sizeof(*k));
	memset(k->data, 0xFF, sizeof(k->data));
	k->keyData = true;
	k->writeCycles = writeCycles;
}

static void start(struct SaveKey* k, uint64_t cycle) {
	if (k->busy && cycle - k->busySince >= k->writeCycles) {
		k->busy = false;
	}
	k->state = k->busy ? IDLE : ACKNOWLEDGE;
	k->count = 0;
	k->bits = 0;
	k->packet[0] = 0;
}

static void stop(struct SaveKey* k, uint64_t cycle) {
	if (k->state == BYTE_IN && k->bits == 1 && k->count > 3) {
		k->busy = true;
		k->busySince = cycle;
		for (uint32_t i = 3; i < k->count; i++) {
			k->data[k->address++ & (SAVEKEY_SIZE - 1)] = k->packet[i];
			if (!(k->address & (PAGE - 1))) {
				break;
			}
		}
	}
	k->state = IDLE;
}

static void clockFalls(struct SaveKey* k) {
	switch (k->state) {
	case BYTE_IN:
		k->bits = k->bits << 1 | k->consoleData;
		if (k->bits & 256) {
			if (!k->count) {
				// The control byte
				k->packet[0] = (uint8_t) k->bits;
				if (k->bits == 0x1A0) {
					k->state = ACKNOWLEDGE;
					k->keyData = false;
				} else if (k->bits == 0x1A1) {
					k->state = WAIT_ACK;
					k->keyData = false;
				} else {
					k->state = IDLE;
				}
			} else {
				k->state = ACKNOWLEDGE;
				k->keyData = false;
			}
		}
		break;
	case ACKNOWLEDGE:
		if (k->bits) {
			if (!k->count) {
				k->packet[0] = (uint8_t) k->bits;
				k->count = 1;
			} else if (k->count < sizeof(k->packet)) {
				k->packet[k->count++] = (uint8_t) k->bits;
				k->address = (uint16_t) (k->packet[1] << 8 | k->packet[2]);
			}
		}
		k->keyData = true;
		k->bits = 1;
		k->state = BYTE_IN;
		break;
	case WAIT_ACK:
		if (k->consoleData && k->keyData) {
			// Not acknowledged: the read is over
			k->state = IDLE;
			break;
		}
		k->state = BYTE_OUT;
		k->bits = (uint32_t) k->data[k->address & (SAVEKEY_SIZE - 1)] << 1 | 1;
		// fall through
	case BYTE_OUT:
		k->keyData = k->bits & 256;
		k->bits <<= 1;
		if (!(k->bits & 510)) {
			k->state = WAIT_ACK;
			k->keyData = true;
			k->address++;
		}
		break;
	}
}

void saveKeyLines(struct SaveKey* k, bool clock, bool data, uint64_t cycle) {
	if (clock) {
		k->clock = true;
	} else {
		if (k->clock) {
			clockFalls(k);
		}
		k->clock = false;
	}
	if (data) {
		if (!k->consoleData && k->keyData && k->clock) {
			stop(k, cycle);
		}
		k->consoleData = true;
	} else {
		if (k->consoleData && k->keyData && k->clock) {
			start(k, cycle);
		}
		k->consoleData = false;
	}
}

void saveKeyLoaded(struct SaveKey* k, uint32_t writeCycles) {
	k->writeCycles = writeCycles;
	if (k->state > WAIT_ACK) {
		k->state = IDLE;
	}
	STATE_BELOW(k->count, sizeof(k->packet) + 1);
	STATE_BOOL(k->consoleData);
	STATE_BOOL(k->keyData);
	STATE_BOOL(k->clock);
	STATE_BOOL(k->busy);
}
