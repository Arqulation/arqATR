/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "atr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <time.h>
#include <unistd.h>
#endif

static double monotonicSeconds(void) {
#ifdef _WIN32
	static LARGE_INTEGER frequency;
	LARGE_INTEGER now;
	if (!frequency.QuadPart) {
		QueryPerformanceFrequency(&frequency);
	}
	QueryPerformanceCounter(&now);
	return (double) now.QuadPart / frequency.QuadPart;
#else
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec + now.tv_nsec * 1e-9;
#endif
}

// atrrun [options] <game> [frames]: runs a game headless and prints a hash of its last frame and
// of all its sound. The checks and the test suites are built on it.
//   --system 2600|5200|7800|lynx|800   instead of telling by the file
//   --bios <file>                  the console's BIOS or boot ROM
//   --bios2 <file>                 a second ROM (the 8-bit computers' BASIC, Atari's 7800 High Score Cart)
//   --disk <file>                  a disk in the 8-bit computers' drive 1 beside a program file
//   --region ntsc|pal|secam
//   --mode exact|balanced|fast     how closely the console is followed (exact by default)
//   --ppm <file>                   the last frame as a picture
//   --ppm-every <n> <prefix>       every nth frame as <prefix>NNNNN.ppm
//   --ppm-range <a> <b> <prefix>   every frame from the ath to the bth
//   --wav <file>                   the sound
//   --hash-every <n>               a line with the frame's hash every n frames
//   --input <file>                 lines of "frame port buttons x y", "frame console bits",
//                                  "frame key code" (hex), each holding from that frame on, or
//                                  "frame disk n": the game's disk (0), the save disk (1) or none
//                                  (FF) put in drive 1
//   --dump <file>                  the console's RAM after the last frame
//   --save <file>                  the save memory: read before the first frame if the file is
//                                  there, written after the last
//   --state-check                  saves and reloads a state every frame; the hashes must not change
//   --runahead                     runs each frame, takes it back with a state and runs it again, as
//                                  run-ahead does; the hashes must not change
//   --option key=value             a core option (may repeat)
//   --host-stats                   report host frame rate and speed relative to emulated real time

static uint8_t* readFile(const char* path, size_t* size) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	*size = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* data = malloc(*size + 1);
	if (fread(data, 1, *size, f) != *size) {
		free(data);
		data = NULL;
	}
	fclose(f);
	return data;
}

static uint64_t fnv(uint64_t hash, const void* data, size_t size) {
	const uint8_t* p = data;
	for (size_t i = 0; i < size; i++) {
		hash = (hash ^ p[i]) * 0x100000001B3ull;
	}
	return hash;
}

static uint64_t frameHash(const struct AtrVideo* v) {
	uint64_t hash = 0xCBF29CE484222325ull;
	hash = fnv(hash, &v->width, sizeof(v->width));
	hash = fnv(hash, &v->height, sizeof(v->height));
	for (int y = 0; y < v->height; y++) {
		hash = fnv(hash, v->pixels + (size_t) y * v->pitch, v->width * sizeof(uint32_t));
	}
	return hash;
}

static void writePpm(const char* path, const struct AtrVideo* v) {
	FILE* f = fopen(path, "wb");
	if (!f) {
		return;
	}
	fprintf(f, "P6\n%d %d\n255\n", v->width, v->height);
	for (int y = 0; y < v->height; y++) {
		for (int x = 0; x < v->width; x++) {
			uint32_t p = v->pixels[(size_t) y * v->pitch + x];
			uint8_t rgb[3] = { p >> 16, p >> 8, p };
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
}

static const char* options[64][2];
static int optionCount;

static const char* option(const char* key) {
	for (int i = 0; i < optionCount; i++) {
		if (!strcmp(options[i][0], key)) {
			return options[i][1];
		}
	}
	return NULL;
}

static bool writeFile(const char* path, const void* data, size_t size) {
	FILE* f = fopen(path, "wb");
	bool good = f && fwrite(data, 1, size, f) == size;
	if (f) {
		fclose(f);
	}
	return good;
}

static uint64_t fuzzRandom;

static uint32_t fuzzNext(void) {
	fuzzRandom = fuzzRandom * 6364136223846793005ull + 1442695040888963407ull;
	return (uint32_t) (fuzzRandom >> 33);
}

#ifndef _WIN32
static void fuzzHang(int signal) {
	(void) signal;
	static const char message[] = "fuzz: a state hung the console\n";
	(void) !write(2, message, sizeof(message) - 1);
	_exit(3);
}
#endif

// --fuzz-states: the state as saved must load and save again byte for byte; then each round spoils a
// few runs of the state's bytes (any byte, or the ends of a range), loads it, which may refuse it, and
// runs on. Built with the address and undefined behaviour sanitizers, a read past a table or a shift out
// of range stops it; a state that keeps the console from finishing a frame stops it too.
static int fuzzStates(const struct AtrCore* core, void* console, long rounds, uint64_t seed) {
	size_t size = core->stateSize(console);
	uint8_t* saved = malloc(size);
	uint8_t* again = malloc(size);
	uint8_t* spoilt = malloc(size);
	if (!saved || !again || !spoilt || !core->stateSave(console, saved) || !core->stateLoad(console, saved, size)
		|| !core->stateSave(console, again) || memcmp(saved, again, size)) {
		fprintf(stderr, "fuzz: the state didn't save, load and save the same\n");
		for (size_t i = 0, shown = 0; saved && again && i < size && shown < 16; i++) {
			if (saved[i] != again[i]) {
				fprintf(stderr, "fuzz: byte %zu was %02X, then %02X\n", i, saved[i], again[i]);
				shown++;
			}
		}
		return 1;
	}
	fuzzRandom = seed;
	struct AtrInput input;
	memset(&input, 0, sizeof(input));
	long refused = 0;
#ifndef _WIN32
	signal(SIGALRM, fuzzHang);
#endif
	for (long round = 0; round < rounds; round++) {
		memcpy(spoilt, saved, size);
		int runs = 1 + (int) (fuzzNext() % 8);
		for (int r = 0; r < runs; r++) {
			size_t at = (size_t) (((uint64_t) fuzzNext() << 32 | fuzzNext()) % size);
			size_t length = 1 + fuzzNext() % 16;
			uint32_t kind = fuzzNext() % 4;
			for (size_t i = at; i < at + length && i < size; i++) {
				spoilt[i] = kind == 0 ? 0xFF : kind == 1 ? 0 : (uint8_t) fuzzNext();
			}
		}
		if (!core->stateLoad(console, spoilt, size)) {
			refused++;
		}
#ifndef _WIN32
		alarm(20);
#endif
		for (int frame = 0; frame < 10; frame++) {
			input.port[0].buttons = fuzzNext() & 0xFF;
			core->run(console, &input);
			int16_t samples[4096 * 2];
			while (core->audio(console, samples, 4096) > 0) {
			}
		}
#ifndef _WIN32
		alarm(0);
#endif
		if (!core->stateLoad(console, saved, size)) {
			fprintf(stderr, "fuzz: round %ld: the saved state no longer loads\n", round);
			return 1;
		}
	}
	printf("fuzz: %ld rounds, %ld states refused\n", rounds, refused);
	free(saved);
	free(again);
	free(spoilt);
	return 0;
}

struct Event {
	long frame;
	int port;
	uint32_t buttons;
	int x, y;
};

int main(int argc, char** argv) {
	const char* path = NULL;
	const char* biosPath = NULL;
	const char* bios2Path = NULL;
	const char* diskPath = NULL;
	const char* ppm = NULL;
	const char* ppmPrefix = NULL;
	const char* wav = NULL;
	const char* inputPath = NULL;
	const char* dump = NULL;
	const char* savePath = NULL;
	const char* stateIn = NULL;
	const char* stateOut = NULL;
	long fuzzRounds = 0;
	uint64_t fuzzSeed = 1;
	const char* systemName = NULL;
	long frames = 60, hashEvery = 0, ppmEvery = 0, ppmFrom = 0, ppmTo = -1;
	bool stateCheck = false, runAhead = false, framesGiven = false, hostStats = false;
	enum AtrRegion region = ATR_REGION_AUTO;
	for (int i = 1; i < argc; i++) {
		const char* a = argv[i];
		if (!strcmp(a, "--system") && i + 1 < argc) {
			systemName = argv[++i];
		} else if (!strcmp(a, "--bios") && i + 1 < argc) {
			biosPath = argv[++i];
		} else if (!strcmp(a, "--bios2") && i + 1 < argc) {
			bios2Path = argv[++i];
		} else if (!strcmp(a, "--disk") && i + 1 < argc) {
			diskPath = argv[++i];
		} else if (!strcmp(a, "--mode") && i + 1 < argc) {
			const char* m = argv[++i];
			atrMode = !strcmp(m, "fast") ? ATR_FAST : !strcmp(m, "balanced") ? ATR_BALANCED : ATR_EXACT;
		} else if (!strcmp(a, "--region") && i + 1 < argc) {
			const char* r = argv[++i];
			region = !strcmp(r, "pal") ? ATR_REGION_PAL : !strcmp(r, "secam") ? ATR_REGION_SECAM : ATR_REGION_NTSC;
		} else if (!strcmp(a, "--ppm") && i + 1 < argc) {
			ppm = argv[++i];
		} else if (!strcmp(a, "--ppm-every") && i + 2 < argc) {
			ppmEvery = atol(argv[++i]);
			ppmPrefix = argv[++i];
		} else if (!strcmp(a, "--ppm-range") && i + 3 < argc) {
			ppmFrom = atol(argv[++i]);
			ppmTo = atol(argv[++i]);
			ppmPrefix = argv[++i];
		} else if (!strcmp(a, "--wav") && i + 1 < argc) {
			wav = argv[++i];
		} else if (!strcmp(a, "--hash-every") && i + 1 < argc) {
			hashEvery = atol(argv[++i]);
		} else if (!strcmp(a, "--input") && i + 1 < argc) {
			inputPath = argv[++i];
		} else if (!strcmp(a, "--dump") && i + 1 < argc) {
			dump = argv[++i];
		} else if (!strcmp(a, "--save") && i + 1 < argc) {
			savePath = argv[++i];
		} else if (!strcmp(a, "--state-in") && i + 1 < argc) {
			stateIn = argv[++i];
		} else if (!strcmp(a, "--state-out") && i + 1 < argc) {
			stateOut = argv[++i];
		} else if (!strcmp(a, "--fuzz-states") && i + 2 < argc) {
			fuzzRounds = atol(argv[++i]);
			fuzzSeed = strtoull(argv[++i], NULL, 0);
		} else if (!strcmp(a, "--state-check")) {
			stateCheck = true;
		} else if (!strcmp(a, "--runahead")) {
			runAhead = true;
		} else if (!strcmp(a, "--host-stats")) {
			hostStats = true;
		} else if (!strcmp(a, "--option") && i + 1 < argc && optionCount < 64) {
			char* pair = argv[++i];
			char* equals = strchr(pair, '=');
			if (equals) {
				*equals = 0;
				options[optionCount][0] = pair;
				options[optionCount++][1] = equals + 1;
			}
		} else if (!path) {
			path = a;
		} else if (!framesGiven) {
			frames = atol(a);
			framesGiven = true;
		}
	}
	if (!path) {
		fprintf(stderr, "usage: atrrun [options] <game> [frames]   (options: see tools/atrrun.c)\n");
		return 2;
	}
	size_t size, biosSize = 0;
	uint8_t* data = readFile(path, &size);
	if (!data) {
		fprintf(stderr, "%s: can't read\n", path);
		return 2;
	}
	uint8_t* bios = biosPath ? readFile(biosPath, &biosSize) : NULL;
	size_t bios2Size = 0;
	uint8_t* bios2 = bios2Path ? readFile(bios2Path, &bios2Size) : NULL;
	size_t diskSize = 0;
	uint8_t* disk = diskPath ? readFile(diskPath, &diskSize) : NULL;
	if (diskPath && !disk) {
		fprintf(stderr, "%s: can't read\n", diskPath);
		return 2;
	}
	if (biosPath && !bios) {
		fprintf(stderr, "%s: can't read\n", biosPath);
		return 2;
	}
	const char* name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	const struct AtrCore* core = atrCoreFor(data, size, name);
	if (systemName) {
		core = !strcmp(systemName, "2600") ? &a26Core : !strcmp(systemName, "5200") ? &a52Core
			: !strcmp(systemName, "7800") ? &a78Core : !strcmp(systemName, "lynx") ? &lynxCore
			: !strcmp(systemName, "800") ? &a8Core : NULL;
	}
	if (!core) {
		fprintf(stderr, "%s: no console takes this file (--system names one)\n", path);
		return 2;
	}
	struct AtrGame game = { .data = data, .size = size, .name = name, .bios = bios, .biosSize = biosSize, .bios2 = bios2, .bios2Size = bios2Size,
		.disk = disk, .diskSize = diskSize, .region = region, .option = option };
	char error[256] = "";
	void* console = core->create(&game, error, sizeof(error));
	if (!console) {
		fprintf(stderr, "%s: %s\n", path, error);
		return 1;
	}
	size_t saveSize = 0;
	uint8_t* save = savePath && core->memory ? core->memory(console, ATR_MEMORY_SAVE, &saveSize) : NULL;
	if (save) {
		size_t fileSize = 0;
		uint8_t* file = readFile(savePath, &fileSize);
		if (file) {
			memcpy(save, file, fileSize < saveSize ? fileSize : saveSize);
			free(file);
		}
	}
	if (stateIn) {
		size_t fileSize = 0;
		uint8_t* file = readFile(stateIn, &fileSize);
		if (!file || !core->stateLoad || !core->stateLoad(console, file, fileSize)) {
			fprintf(stderr, "%s: the state didn't load\n", stateIn);
			return 1;
		}
		free(file);
	}

	struct Event* events = NULL;
	int eventCount = 0;
	if (inputPath) {
		FILE* f = fopen(inputPath, "r");
		char line[256];
		while (f && fgets(line, sizeof(line), f)) {
			struct Event e = { 0 };
			char who[32];
			unsigned bits = 0;
			int n = sscanf(line, "%ld %31s %x %d %d", &e.frame, who, &bits, &e.x, &e.y);
			if (n < 3 || line[0] == '#') {
				continue;
			}
			e.port = !strcmp(who, "console") ? -1 : !strcmp(who, "key") ? -2 : !strcmp(who, "disk") ? -3 : atoi(who);
			e.buttons = bits;
			events = realloc(events, (eventCount + 1) * sizeof(*events));
			events[eventCount++] = e;
		}
		if (f) {
			fclose(f);
		}
	}

	FILE* wavFile = wav ? fopen(wav, "wb") : NULL;
	if (wavFile) {
		fseek(wavFile, 44, SEEK_SET);
	}
	uint64_t soundHash = 0xCBF29CE484222325ull;
	long soundFrames = 0;
	struct AtrInput input;
	memset(&input, 0, sizeof(input));
	for (int p = 0; p < 4; p++) {
		input.port[p].gunX = input.port[p].gunY = -1;
	}
	struct AtrVideo video = { 0 };
	size_t stateSize = (stateCheck || runAhead) && core->stateSize ? core->stateSize(console) : 0;
	uint8_t* state = stateSize ? malloc(stateSize) : NULL;
	double emulatedSeconds = 0;
	double hostStart = hostStats ? monotonicSeconds() : 0;
	for (long frame = 0; frame < frames; frame++) {
		for (int i = 0; i < eventCount; i++) {
			if (events[i].frame != frame) {
				continue;
			}
			if (events[i].port == -3) {
				if (core->insertDisk) {
					core->insertDisk(console, events[i].buttons == 0xFF ? -1 : (int) events[i].buttons);
				}
			} else if (events[i].port == -2) {
				input.key = (uint16_t) events[i].buttons;
			} else if (events[i].port < 0) {
				input.console = events[i].buttons;
			} else if (events[i].port < 4) {
				input.port[events[i].port].buttons = events[i].buttons;
				input.port[events[i].port].x = events[i].x;
				input.port[events[i].port].y = events[i].y;
			}
		}
		if (state) {
			bool good = core->stateSave(console, state);
			if (good && runAhead) {
				core->run(console, &input);
				int16_t ahead[4096 * 2];
				while (core->audio(console, ahead, 4096) > 0) {
				}
			}
			if (!good || !core->stateLoad(console, state, stateSize)) {
				fprintf(stderr, "frame %ld: the state didn't save and load\n", frame);
				return 1;
			}
		}
		core->run(console, &input);
		const char* notice = core->notice ? core->notice(console) : NULL;
		if (notice) {
			fprintf(stderr, "frame %ld: %s\n", frame + 1, notice);
		}
		if (hostStats && core->fps) {
			double frameRate = core->fps(console);
			if (frameRate > 0) {
				emulatedSeconds += 1.0 / frameRate;
			}
		}
		core->video(console, &video);
		int16_t samples[4096 * 2];
		int count;
		while ((count = core->audio(console, samples, 4096)) > 0) {
			soundHash = fnv(soundHash, samples, count * 2 * sizeof(int16_t));
			soundFrames += count;
			if (wavFile) {
				fwrite(samples, sizeof(int16_t) * 2, count, wavFile);
			}
		}
		if (hashEvery && (frame + 1) % hashEvery == 0) {
			printf("frame %ld %016llx\n", frame + 1, (unsigned long long) frameHash(&video));
		}
		if ((ppmEvery && (frame + 1) % ppmEvery == 0) || (frame + 1 >= ppmFrom && frame + 1 <= ppmTo)) {
			char file[1024];
			snprintf(file, sizeof(file), "%s%05ld.ppm", ppmPrefix, frame + 1);
			writePpm(file, &video);
		}
	}
	double hostElapsed = hostStats ? monotonicSeconds() - hostStart : 0;
	if (video.pixels) {
		printf("%s %dx%d %.4f fps, frame %ld %016llx, sound %ld %016llx\n", core->name, video.width, video.height,
			core->fps(console), frames, (unsigned long long) frameHash(&video), soundFrames,
			(unsigned long long) soundHash);
		if (ppm) {
			writePpm(ppm, &video);
		}
	}
	if (hostStats && hostElapsed > 0) {
		double hostFps = frames / hostElapsed;
		double speed = emulatedSeconds / hostElapsed;
		printf("host: %.3f s, %.2f frames/s, %.2fx real time (emulated %.2f fps)\n", hostElapsed, hostFps, speed,
			emulatedSeconds > 0 ? frames / emulatedSeconds : 0);
	}
	if (wavFile) {
		uint32_t bytes = (uint32_t) (soundFrames * 4), rate = ATR_SAMPLE_RATE;
		uint8_t header[44] = "RIFF....WAVEfmt ";
		uint32_t fields[] = { 16, 0x00020001, rate, rate * 4, 0x00100004 };
		uint32_t riff = bytes + 36;
		memcpy(header + 4, &riff, 4);
		memcpy(header + 16, fields, sizeof(fields));
		memcpy(header + 36, "data", 4);
		memcpy(header + 40, &bytes, 4);
		fseek(wavFile, 0, SEEK_SET);
		fwrite(header, 1, 44, wavFile);
		fclose(wavFile);
	}
	if (dump && core->memory) {
		size_t ramSize = 0;
		uint8_t* ram = core->memory(console, ATR_MEMORY_RAM, &ramSize);
		FILE* f = fopen(dump, "wb");
		if (f && ram) {
			fwrite(ram, 1, ramSize, f);
		}
		if (f) {
			fclose(f);
		}
	}
	if (stateOut) {
		size_t size = core->stateSize(console);
		uint8_t* out = malloc(size);
		if (!out || !core->stateSave(console, out) || !writeFile(stateOut, out, size)) {
			fprintf(stderr, "%s: the state didn't save\n", stateOut);
			return 1;
		}
		free(out);
	}
	if (fuzzRounds && fuzzStates(core, console, fuzzRounds, fuzzSeed)) {
		return 1;
	}
	if (save) {
		FILE* f = fopen(savePath, "wb");
		if (f) {
			fwrite(save, 1, saveSize, f);
			fclose(f);
		}
	}
	core->destroy(console);
	return 0;
}
