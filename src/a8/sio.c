/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "a8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The serial bus and an Atari 810 disk drive on it. The computer sends a command frame (device,
// command, two bytes of argument and a checksum) while it holds the command line low; the drive
// answers byte by byte at 19200 baud: A to acknowledge, then C (complete) or E (error) and any data
// frame (ATR_SIO=1 traces it all). Disk images: ATR and XFD hold the sectors; ATX also holds where each sector lies on its
// track, its controller status and any weak bytes, so a protected disk reads as it did, duplicates
// and errors included; an SCP image's flux is read into the same form. Times are in machine cycles;
// the drive's figures follow atari800's.

enum {
	BYTE_CYCLES = 940,          // one byte at the bus's 19040 baud: ten bits
	ACK_DELAY = 1600,           // from the command line going high to the acknowledgment
	COMPLETE_DELAY = 2000,      // an ordinary image's operation
	ROTATION = 372706,          // 288 rpm
	TRACK_STEP = 35780,
	HEAD_SETTLE = 70134,
	SECTOR_READ = 29014,
	TRACK_UNITS = 26042,        // ATX sector positions run 0 to this around the track
	MISSING_SECTOR = 2 * ROTATION + 14453,
};

static uint16_t le16(const uint8_t* p) {
	return p[0] | p[1] << 8;
}

static uint32_t le32(const uint8_t* p) {
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
}

static bool loadAtx(struct A8Disk* d, char* error, size_t errorSize) {
	const uint8_t* f = d->image;
	uint32_t size = d->size;
	if (size < 48) {
		snprintf(error, errorSize, "ATX image too short");
		return false;
	}
	d->atx = true;
	d->sectorSize = 128;
	d->sectors = 720;
	uint64_t track = le32(f + 28);
	while (track && track + 32 <= size) {
		uint32_t next = le32(f + track);
		uint16_t type = le16(f + track + 4);
		uint8_t number = f[track + 8];
		uint16_t count = le16(f + track + 10);
		uint64_t chunk = track + le32(f + track + 20);
		if (!next) {
			break;
		}
		if (type == 0 && number < 40) {
			struct A8Track* t = &d->track[number];
			// The chunks: the sector list, then sector data and extras (weak bytes among them)
			while (chunk + 8 <= size && chunk < track + next) {
				uint64_t chunkSize = le32(f + chunk);
				uint8_t chunkType = f[chunk + 4];
				uint8_t index = f[chunk + 5];
				if (!chunkSize) {
					break;
				}
				if (chunkType == 1) {
					for (uint16_t i = 0; i < count && t->count < 64 && chunk + 8 + i * 8 + 8 <= size; i++) {
						const uint8_t* h = f + chunk + 8 + i * 8;
						struct A8Sector* s = &t->sector[t->count];
						if (track + le32(h + 4) + 128 > size) {
							continue;
						}
						t->number[t->count] = h[0];
						s->status = h[1];
						s->angle = le16(h + 2);
						s->offset = (uint32_t) (track + le32(h + 4));
						s->weak = 0xFFFF;
						t->count++;
					}
				} else if (chunkType == 0x10 && index < t->count) {
					t->sector[index].weak = le16(f + chunk + 6);
				}
				chunk += chunkSize;
			}
		}
		track += next;
	}
	return true;
}

// SCP flux images (SuperCard Pro): each track's flux read as an 810 reads it, FM at 4 microseconds
// a half-cell, into the ATX form: where each sector's header starts, the controller's status, the
// data, and where the bytes start that read differently from one turn to the next.

static uint16_t crc16(uint16_t crc, uint8_t byte) {
	crc ^= (uint16_t) (byte << 8);
	for (int i = 0; i < 8; i++) {
		crc = crc & 0x8000 ? (uint16_t) (crc << 1 ^ 0x1021) : (uint16_t) (crc << 1);
	}
	return crc;
}

// A track's flux as half-cells: whether each has a flux change, and when it starts
struct Cells {
	uint8_t* bit;
	uint32_t* time;
	uint32_t count, capacity;
};

static bool cellPush(struct Cells* c, uint8_t bit, uint32_t time) {
	if (c->count == c->capacity) {
		// A track's turns hold a few million half-cells at most
		if (c->capacity >= 1u << 25) {
			return false;
		}
		uint32_t capacity = c->capacity ? c->capacity * 2 : 65536;
		uint8_t* b = realloc(c->bit, capacity);
		if (b) {
			c->bit = b;
		}
		uint32_t* t = realloc(c->time, capacity * sizeof(uint32_t));
		if (t) {
			c->time = t;
		}
		if (!b || !t) {
			return false;
		}
		c->capacity = capacity;
	}
	c->bit[c->count] = bit;
	c->time[c->count++] = time;
	return true;
}

// The byte whose data bits follow a half-cell (each clock half-cell, then its data half-cell)
static uint8_t cellByte(const struct Cells* c, uint32_t at) {
	uint8_t byte = 0;
	for (int i = 0; i < 8; i++) {
		byte = (uint8_t) (byte << 1 | c->bit[at + i * 2 + 1]);
	}
	return byte;
}

// The flux of a track's turns, one after another, as half-cells; the half-cell's length follows the
// disk's speed
static bool scpCells(struct Cells* c, const uint8_t* f, uint32_t size, uint32_t track, unsigned turns, double half) {
	double cell = half;
	uint32_t now = 0;
	for (unsigned r = 0; r < turns; r++) {
		const uint8_t* entry = f + track + 4 + r * 12;
		uint32_t count = le32(entry + 4);
		uint64_t at = (uint64_t) track + le32(entry + 8);
		if (at > size || count > (size - at) / 2) {
			return false;
		}
		uint32_t wait = 0;
		for (uint32_t i = 0; i < count; i++) {
			uint32_t v = (uint32_t) (f[at + i * 2] << 8 | f[at + i * 2 + 1]);
			if (!v) {
				wait += 65536;
				continue;
			}
			v += wait;
			wait = 0;
			int n = (int) (v / cell + 0.5);
			n = n < 1 ? 1 : n > 64 ? 64 : n;
			for (int k = 0; k < n; k++) {
				if (!cellPush(c, k == n - 1, now + (uint32_t) ((uint64_t) v * k / n))) {
					return false;
				}
			}
			now += v;
			if (n <= 2) {
				cell += (v / (double) n - cell) / 32;
				cell = cell < half * 0.9 ? half * 0.9 : cell > half * 1.1 ? half * 1.1 : cell;
			}
		}
	}
	return true;
}

// A sector header and its data as found in the flux
struct Found {
	uint32_t time;
	uint8_t number, status;
	uint8_t data[128];
};

// The sectors on a track: headers whose CRC holds and that name this track, each with the data
// mark the controller finds after it, if any
static int scpSectors(const struct Cells* c, unsigned trackNumber, struct Found* found, int max) {
	int count = 0;
	uint16_t shift = 0;
	for (uint32_t i = 0; i < c->count && count < max; i++) {
		shift = (uint16_t) (shift << 1 | c->bit[i]);
		// The ID mark: $FE with the clock $C7
		if (shift != 0xF57E || i + 1 + 6 * 16 > c->count) {
			continue;
		}
		uint8_t id[6];
		uint16_t crc = crc16(0xFFFF, 0xFE);
		for (int k = 0; k < 6; k++) {
			id[k] = cellByte(c, i + 1 + k * 16);
			crc = crc16(crc, id[k]);
		}
		if (crc || id[0] != trackNumber) {
			continue;
		}
		struct Found* s = &found[count++];
		s->time = c->time[i - 15];
		s->number = id[2];
		s->status = 0x10;
		memset(s->data, 0, sizeof(s->data));
		// The data mark ($F8 to $FB with the clock $C7) within the gap that follows
		uint32_t from = i + 1 + 6 * 16;
		uint16_t look = 0;
		for (uint32_t j = from; j < from + 40 * 16 && j < c->count; j++) {
			look = (uint16_t) (look << 1 | c->bit[j]);
			if (look != 0xF56F && look != 0xF56E && look != 0xF56B && look != 0xF56A) {
				continue;
			}
			unsigned length = 128u << (id[3] & 3);
			if (j + 1 + (length + 2) * 16 > c->count) {
				break;
			}
			uint8_t mark = cellByte(c, j - 15);
			crc = crc16(0xFFFF, mark);
			for (unsigned k = 0; k < length + 2; k++) {
				uint8_t byte = cellByte(c, j + 1 + k * 16);
				// The 810 keeps its data inverted on the disk
				if (k < 128) {
					s->data[k] = (uint8_t) ~byte;
				}
				crc = crc16(crc, byte);
			}
			// A longer sector overruns the drive's buffer; $F8 is a deleted sector
			s->status = (uint8_t) ((crc ? 0x08 : 0) | (length > 128 ? 0x04 : 0) | (mark == 0xF8 ? 0x20 : 0));
			i = j + (length + 2) * 16;
			break;
		}
		// One the flux ends in can't be told from a missing data mark
		if (s->status == 0x10 && from + (40 + 130) * 16 > c->count) {
			count--;
		}
	}
	return count;
}

static bool loadScp(struct A8Disk* d, char* error, size_t errorSize) {
	const uint8_t* f = d->image;
	uint32_t size = d->size;
	unsigned turns = f[5];
	if (size < 16 + 168 * 4 || !turns || f[9] || f[11]) {
		snprintf(error, errorSize, "SCP image too short or of a kind not read (16-bit flux at 25 ns only)");
		return false;
	}
	enum { MAX = 64 };
	struct Found* found = malloc(sizeof(struct Found) * MAX * 40);
	uint8_t* image = malloc(128 * MAX * 40);
	if (!found || !image) {
		free(found);
		free(image);
		return false;
	}
	uint32_t used = 0;
	// Side 0's tracks are the even entries
	for (unsigned number = 0; number < 40; number++) {
		uint32_t track = le32(f + 16 + number * 8);
		if (!track || (uint64_t) track + 4 + turns * 12 > size || memcmp(f + track, "TRK", 3)) {
			continue;
		}
		// The 810 turns at 288 rpm and writes a half-cell every 4 microseconds: as a share of the
		// turn, whatever speed the flux was read at
		uint32_t turn = le32(f + track + 4);
		struct Cells c = { 0 };
		if (!turn || !scpCells(&c, f, size, track, turns, turn * (4.0 * 288 / 60e6))) {
			free(c.bit);
			free(c.time);
			continue;
		}
		struct Found* all = found + number * MAX;
		int count = scpSectors(&c, number, all, MAX);
		free(c.bit);
		free(c.time);
		// The middle turn's sectors (the flux runs on into the next, so one across the index is
		// whole), weak where another turn read them differently
		unsigned base = turns > 1 ? 1 : 0;
		uint32_t start[256];
		uint32_t at = 0;
		for (unsigned r = 0; r < turns && r < 255; r++) {
			start[r] = at;
			at += le32(f + track + 4 + r * 12);
		}
		start[turns < 255 ? turns : 255] = at;
		uint32_t length = start[base + 1] - start[base];
		struct A8Track* t = &d->track[number];
		for (int i = 0; i < count && t->count < MAX; i++) {
			const struct Found* s = &all[i];
			if (s->time < start[base] || s->time >= start[base + 1]) {
				continue;
			}
			uint32_t angle = s->time - start[base];
			struct A8Sector* out = &t->sector[t->count];
			t->number[t->count++] = s->number;
			out->status = s->status;
			out->angle = (uint16_t) ((uint64_t) angle * TRACK_UNITS / length);
			out->offset = used;
			out->weak = 0xFFFF;
			memcpy(image + used, s->data, 128);
			used += 128;
			for (int k = 0; k < count; k++) {
				const struct Found* o = &all[k];
				unsigned r = 0;
				while (r + 1 < turns && o->time >= start[r + 1]) {
					r++;
				}
				int32_t off = (int32_t) (o->time - start[r]) - (int32_t) angle;
				if (k == i || o->number != s->number || r == base || off < -(int32_t) (length / 50) || off > (int32_t) (length / 50)
					|| ((o->status | s->status) & 0x10)) {
					continue;
				}
				for (unsigned b = 0; b < 128 && b < out->weak; b++) {
					if (o->data[b] != s->data[b]) {
						out->weak = (uint16_t) b;
					}
				}
			}
		}
	}
	free(found);
	free(d->image);
	d->image = image;
	d->size = used;
	d->atx = true;
	d->sectorSize = 128;
	d->sectors = 720;
	return true;
}

// What the player is told when the game's disk refuses a write
static const char PROTECTED[] = "The game disk is write-protected: save to drive 2, or put the save disk in drive 1 (Disc Control)";

bool a8SaveDisk(struct A8Disk* d) {
	enum { SECTORS = 720 };
	memset(d, 0, sizeof(*d));
	d->image = calloc(SECTORS, 128);
	if (!d->image) {
		return false;
	}
	d->size = SECTORS * 128;
	d->sectorSize = 128;
	d->sectors = SECTORS;
	d->save = true;
	// The VTOC (sector 360): DOS 2, 707 sectors and all free, a bit each from sector 0 (1: free);
	// the boot sectors, the VTOC and the directory (361-368, empty) in use
	uint8_t* vtoc = d->image + 359 * 128;
	vtoc[0] = 2;
	vtoc[1] = vtoc[3] = 707 & 0xFF;
	vtoc[2] = vtoc[4] = 707 >> 8;
	for (unsigned sector = 4; sector < SECTORS; sector++) {
		if (sector < 360 || sector > 368) {
			vtoc[10 + sector / 8] |= (uint8_t) (0x80 >> (sector & 7));
		}
	}
	return true;
}

bool a8DiskLoad(struct A8Disk* d, const uint8_t* data, size_t size, char* error, size_t errorSize) {
	memset(d, 0, sizeof(*d));
	if (size > A8_FILE_MOST) {
		snprintf(error, errorSize, "disk image too large (%zu bytes)", size);
		return false;
	}
	d->image = malloc(size);
	if (!d->image) {
		return false;
	}
	memcpy(d->image, data, size);
	d->size = (uint32_t) size;
	d->locked = true;
	if (size >= 16 && !memcmp(data, "AT8X", 4)) {
		return loadAtx(d, error, errorSize);
	}
	if (size >= 16 && !memcmp(data, "SCP", 3)) {
		return loadScp(d, error, errorSize);
	}
	if (size >= 16 && data[0] == 0x96 && data[1] == 0x02) {
		d->sectorSize = le16(data + 4);
		d->dataOffset = 16;
		uint32_t bytes = (uint32_t) (le16(data + 2) | data[6] << 16) * 16;
		if (bytes > size - 16) {
			bytes = (uint32_t) size - 16;
		}
		if (d->sectorSize != 128 && d->sectorSize != 256) {
			snprintf(error, errorSize, "ATR image with %u-byte sectors", d->sectorSize);
			return false;
		}
		d->sectors = d->sectorSize == 128 ? bytes / 128 : (bytes + 384) / 256;
		return true;
	}
	// XFD: the sectors and nothing else
	d->sectorSize = 128;
	d->sectors = (uint16_t) (size / 128);
	return true;
}

void a8DiskFree(struct A8Disk* d) {
	free(d->image);
	d->image = NULL;
}

// Where a sector's bytes are in an ATR or XFD image, and how many
static const uint8_t* sectorAt(const struct A8Disk* d, unsigned sector, unsigned* length) {
	*length = sector <= 3 ? 128 : d->sectorSize;
	if (!sector) {
		return NULL;
	}
	uint32_t at = d->dataOffset;
	if (d->sectorSize == 256 && sector > 3) {
		at += 384 + (sector - 4) * 256;
	} else if (d->sectorSize == 256 && d->size - d->dataOffset == d->sectors * 256u) {
		// Some images store the first three sectors in full 256-byte slots
		at += (sector - 1) * 256;
	} else {
		at += (sector - 1) * 128;
	}
	return at + *length <= d->size ? d->image + at : NULL;
}

// A DOS 2 directory on the disk: sector 360's VTOC and a used entry at sector 361
static bool hasDos(const struct A8Disk* d) {
	if (d->atx || d->sectors < 368) {
		return false;
	}
	unsigned length;
	const uint8_t* vtoc = sectorAt(d, 360, &length);
	const uint8_t* dir = sectorAt(d, 361, &length);
	// The VTOC's DOS code is 2, and a directory entry's flags say in use
	return vtoc && dir && vtoc[0] == 2 && (dir[0] & 0x40) && dir[5] >= 'A' && dir[5] <= 'Z';
}

bool a8DiskHasBasic(const struct A8Disk* d) {
	if (!hasDos(d)) {
		return false;
	}
	// 8 sectors of 8 entries: flags, sector count, first sector, name. Flags of 0 end the directory;
	// bit 7 is a deleted file, bit 6 one in use, and DOS 2.5 marks a file past sector 720 with 3.
	for (unsigned i = 0; i < 64; i++) {
		unsigned length;
		const uint8_t* dir = sectorAt(d, 361 + i / 8, &length);
		if (!dir || !dir[i % 8 * 16]) {
			return false;
		}
		dir += i % 8 * 16;
		if ((dir[0] & 0x80) || !((dir[0] & 0x40) || (dir[0] & 3) == 3)) {
			continue;
		}
		// SAVE writes BASIC's pointers first: LOMEM as 0 and VNTP as $0100
		const uint8_t* file = sectorAt(d, dir[3] | dir[4] << 8, &length);
		if (file && !file[0] && !file[1] && !file[2] && file[3] == 1) {
			return true;
		}
	}
	return false;
}

static uint8_t checksum(const uint8_t* data, unsigned length) {
	unsigned sum = 0;
	for (unsigned i = 0; i < length; i++) {
		sum += data[i];
		sum = (sum & 0xFF) + (sum >> 8);
	}
	return (uint8_t) sum;
}

// Queues the drive's reply: the acknowledgment after ACK_DELAY, then after the operation's time
// the result and any data frame
static void reply(struct A8* a, uint8_t result, uint32_t operation, const uint8_t* data, unsigned length) {
	struct A8Sio* s = &a->sio;
	s->reply[0] = 'A';
	s->reply[1] = result;
	s->replyCount = 2;
	if (data) {
		memcpy(s->reply + 2, data, length);
		s->reply[2 + length] = checksum(data, length);
		s->replyCount = (uint16_t) (3 + length);
	}
	s->replySent = 0;
	s->operation = operation;
	s->nextByte = a8Now(a) + ACK_DELAY;
}

// Just one byte back: an acknowledgment before a write's data frame, or a refusal
static void answer(struct A8* a, uint8_t byte) {
	struct A8Sio* s = &a->sio;
	s->reply[0] = byte;
	s->replyCount = 1;
	s->replySent = 0;
	s->operation = 0;
	s->nextByte = a8Now(a) + ACK_DELAY;
}

// An ATX sector read: the copy the head reaches first after the step and the acknowledgment
static uint8_t readAtx(struct A8* a, struct A8Disk* d, unsigned sector, uint8_t* out, uint32_t* delay) {
	struct A8Sio* s = &a->sio;
	unsigned trackNumber = (sector - 1) / 18, number = (sector - 1) % 18 + 1;
	if (sector < 1 || sector > 720) {
		s->fdcStatus = 0xFF;
		*delay = 1521;
		return 'E';
	}
	unsigned steps = trackNumber > s->headTrack ? trackNumber - s->headTrack : s->headTrack - trackNumber;
	s->headTrack = (uint8_t) trackNumber;
	uint64_t when = a8Now(a) + ACK_DELAY + (steps ? steps * TRACK_STEP + HEAD_SETTLE : 0);
	uint32_t position = (uint32_t) (when % ROTATION);
	const struct A8Track* t = &d->track[trackNumber];
	int best = -1;
	uint32_t bestWait = 0;
	for (int i = 0; i < t->count; i++) {
		if (t->number[i] != number) {
			continue;
		}
		uint32_t at = (uint32_t) ((uint64_t) t->sector[i].angle * ROTATION / TRACK_UNITS);
		uint32_t wait = at >= position ? at - position : ROTATION - position + at;
		if (best < 0 || wait < bestWait) {
			best = i;
			bestWait = wait;
		}
	}
	uint32_t seek = steps ? steps * TRACK_STEP + HEAD_SETTLE : 0;
	if (best < 0) {
		// Not on the track: the controller gives up after two turns
		s->fdcStatus = 0x10;
		*delay = seek + MISSING_SECTOR;
		memset(out, 0, 128);
		return 'E';
	}
	const struct A8Sector* sec = &t->sector[best];
	s->fdcStatus = sec->status;
	*delay = seek + bestWait + SECTOR_READ;
	if (sec->offset + 128 <= d->size) {
		memcpy(out, d->image + sec->offset, 128);
	} else {
		memset(out, 0, 128);
	}
	if (sec->weak < 128) {
		// Weak bytes read differently every time
		for (unsigned i = sec->weak; i < 128; i++) {
			s->weakSeed = s->weakSeed * 1103515245u + 12345u;
			out[i] = (uint8_t) (s->weakSeed >> 16);
		}
	}
	if (sec->status & 0x1C) {
		// Lost data, CRC error or not found: the drive retries before it reports
		*delay += ROTATION + 10000;
		return 'E';
	}
	return 'C';
}

static void command(struct A8* a) {
	struct A8Sio* s = &a->sio;
	uint8_t* f = s->frame;
	if (getenv("ATR_SIO")) {
		fprintf(stderr, "SIO %llu: %02X %02X %02X %02X %02X\n", (unsigned long long) a8Now(a), f[0], f[1], f[2], f[3], f[4]);
	}
	if (checksum(f, 4) != f[4] || f[0] < 0x31 || f[0] > 0x34) {
		// Not for a drive here, or garbled: no answer, and the computer times out
		return;
	}
	struct A8Disk* d = &a->disk[f[0] - 0x31];
	// A program file's disk: DOS booted from it before the program loaded, so the OS's own boot
	// finds no drive
	if (!d->image || a->xexPhase == A8_XEX_WAIT) {
		return;
	}
	s->drive = f[0] - 0x31;
	unsigned sector = f[2] | f[3] << 8;
	uint8_t data[256];
	switch (f[1] & 0x7F) {
	case 0x52: {
		// Read a sector
		uint32_t delay = COMPLETE_DELAY;
		unsigned length = 128;
		uint8_t result = 'C';
		if (d->atx) {
			result = readAtx(a, d, sector, data, &delay);
		} else {
			const uint8_t* p = sector >= 1 && sector <= d->sectors ? sectorAt(d, sector, &length) : NULL;
			if (p) {
				memcpy(data, p, length);
				s->fdcStatus = 0;
			} else {
				memset(data, 0, sizeof(data));
				s->fdcStatus = 0x10;
				result = 'E';
			}
		}
		s->driveStatus = result == 'E' ? 0x14 : 0x10;
		if (getenv("ATR_SIO")) {
			fprintf(stderr, "  read %u -> %c fdc %02X delay %u\n", sector, result, s->fdcStatus, delay);
		}
		reply(a, result, delay, data, length);
		break;
	}
	case 0x53:
		// Status: the drive's, the controller's (inverted), the format timeout
		data[0] = s->driveStatus | (d->locked ? 0x08 : 0) | (d->sectorSize == 256 ? 0x20 : 0);
		data[1] = (uint8_t) ~s->fdcStatus;
		data[2] = 0xE0;
		data[3] = 0;
		reply(a, 'C', COMPLETE_DELAY, data, 4);
		break;
	case 0x50:
	case 0x57: {
		// Write a sector: the data frame comes next
		unsigned length = sector <= 3 ? 128 : d->sectorSize;
		if (sector < 1 || sector > d->sectors) {
			s->driveStatus = 0x14;
			answer(a, 'N');
			return;
		}
		answer(a, 'A');
		s->expect = (uint16_t) (length + 1);
		s->writeCount = 0;
		s->writeSector = (uint16_t) sector;
		break;
	}
	case 0x21:
		// Format: every sector cleared, and a sector of $FF back for the bad-sector list
		if (d->locked) {
			a->notice = PROTECTED;
		} else {
			memset(d->image + d->dataOffset, 0, d->size - d->dataOffset);
		}
		memset(data, 0xFF, sizeof(data));
		reply(a, d->locked ? 'E' : 'C', 2 * ROTATION, data, d->sectorSize);
		break;
	default:
		// Commands an 810 doesn't know
		answer(a, 'N');
		break;
	}
}

void a8SioCommandLine(struct A8* a, bool asserted) {
	struct A8Sio* s = &a->sio;
	if (getenv("ATR_SIO")) {
		fprintf(stderr, "command line %d at %llu, %d bytes\n", asserted, (unsigned long long) a8Now(a), s->frameCount);
	}
	if (asserted) {
		// A new command: whatever was going on stops
		s->frameCount = 0;
		s->replyCount = s->replySent = 0;
		s->expect = 0;
		s->nextByte = UINT64_MAX;
	} else if (s->command && s->frameCount == 5) {
		command(a);
	}
	s->command = asserted;
}

void a8SioSend(struct A8* a, uint8_t byte) {
	struct A8Sio* s = &a->sio;
	uint64_t now = a8Now(a);
	s->sentBy = (s->sentBy > now ? s->sentBy : now) + BYTE_CYCLES;
	if (getenv("ATR_SIO")) {
		fprintf(stderr, "  out %02X cmd %d\n", byte, s->command);
	}
	if (s->command) {
		if (s->frameCount < 5) {
			s->frame[s->frameCount++] = byte;
		}
		return;
	}
	if (!s->expect) {
		return;
	}
	// A write's data frame
	s->writeData[s->writeCount++] = byte;
	if (s->writeCount < s->expect) {
		return;
	}
	s->expect = 0;
	struct A8Disk* d = &a->disk[s->drive];
	unsigned length;
	uint8_t* p = (uint8_t*) sectorAt(d, s->writeSector, &length);
	bool good = p && checksum(s->writeData, length) == s->writeData[length] && !d->locked;
	if (good) {
		memcpy(p, s->writeData, length);
	}
	if (d->locked) {
		// The drive takes the data, then finds the disk write-protected
		a->notice = PROTECTED;
	}
	s->driveStatus = good ? 0x10 : 0x14;
	reply(a, good ? 'C' : 'E', COMPLETE_DELAY, NULL, 0);
	// The acknowledgment follows the frame's last bit, not its last byte's handing over
	s->nextByte = s->sentBy + ACK_DELAY;
}

// The serial input line as the drive drives it (mark true), and whether a byte is under way on it:
// each reply byte's start bit, eight data bits from the lowest and stop bit end where it arrives
bool a8SioLine(const struct A8* a, bool* busy) {
	const struct A8Sio* s = &a->sio;
	*busy = false;
	if (s->nextByte == UINT64_MAX || s->replySent >= s->replyCount) {
		return true;
	}
	uint64_t now = a8Now(a);
	if (now >= s->nextByte || now + BYTE_CYCLES < s->nextByte) {
		return true;
	}
	*busy = true;
	unsigned bit = (unsigned) ((now + BYTE_CYCLES - s->nextByte) * 10 / BYTE_CYCLES);
	if (bit == 0) {
		return false;
	}
	return bit >= 9 || (s->reply[s->replySent] >> (bit - 1) & 1);
}

void a8SioTick(struct A8* a) {
	struct A8Sio* s = &a->sio;
	if (s->replySent >= s->replyCount) {
		s->nextByte = UINT64_MAX;
		return;
	}
	pokeySerialIn(&a->pokey, s->reply[s->replySent++]);
	if (s->replySent >= s->replyCount) {
		s->nextByte = UINT64_MAX;
		return;
	}
	uint32_t wait = BYTE_CYCLES;
	if (s->replySent == 1 && s->operation > wait) {
		// After the acknowledgment: the operation itself
		wait = s->operation;
	}
	s->nextByte = a8Now(a) + wait;
}
