/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Runs a game side by side on two ways of running the CPU (enum CpuCore: 0 the recompiler, 1 the block
// interpreter, 2 the interpreter) and stops at the first frame after which their states differ. With
// one, times it. Buttons are pressed at random, the same on both. With "states", the second console
// carries on from a state of its own every 50 frames.
// usage: corecmp bios.bin rom.gba frames core [core [states]]

#include "gba.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint8_t bios[SIZE_BIOS];

static struct GBA* load(const uint8_t* rom, size_t romSize, int core) {
	struct GBA* gba = gbaCreate();
	if (!gba) {
		exit(2);
	}
	gbaLoadBios(gba, bios, sizeof(bios));
	gbaLoadRom(gba, rom, romSize);
	gbaSetCpuCore(gba, (enum CpuCore) core);
	gbaReset(gba, true);
	return gba;
}

static void runFrame(struct GBA* gba, uint16_t keys) {
	uint32_t const frame = gba->video.frameCounter;
	gbaSetKeys(gba, keys);
	while (gba->video.frameCounter == frame) {
		gbaRunPart(gba);
	}
}

static double now(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double) t.tv_sec + (double) t.tv_nsec / 1e9;
}

#define PART(field) { #field, offsetof(struct GBA, field), sizeof(((struct GBA*) 0)->field) }
static const struct {
	const char* name;
	size_t at;
	size_t size;
} parts[] = {
	PART(cpu.r), PART(cpu.cpsr), PART(cpu.spsr), PART(cpu.prefetch), PART(io), PART(iwram), PART(ewram),
	PART(vram), PART(palette), PART(oam),
};

int main(int argc, char** argv) {
	if (argc < 5) {
		fprintf(stderr, "usage: %s bios.bin rom.gba frames core [core [states]]\n", argv[0]);
		return 2;
	}
	FILE* f = fopen(argv[1], "rb");
	if (!f || fread(bios, 1, sizeof(bios), f) != sizeof(bios)) {
		return 2;
	}
	fclose(f);
	f = fopen(argv[2], "rb");
	if (!f) {
		return 2;
	}
	fseek(f, 0, SEEK_END);
	size_t const romSize = (size_t) ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* const rom = malloc(romSize);
	if (!rom || fread(rom, 1, romSize, f) != romSize) {
		return 2;
	}
	fclose(f);
	int const frames = atoi(argv[3]);
	struct GBA* const a = load(rom, romSize, atoi(argv[4]));
	struct GBA* const b = argc > 5 ? load(rom, romSize, atoi(argv[5])) : NULL;
	void* const state = malloc(gbaStateSize());
	uint32_t random = 1;
	uint16_t keys = 0;
	double const start = now();
	for (int i = 0; i < frames; ++i) {
		if (i % 12 == 0) {
			random = random * 1103515245 + 12345;
			keys = random >> 28 & 1 ? 1 << (random >> 16) % 10 : 0;
			// Start and A often enough to get into a game
			keys = random >> 29 == 3 ? 8 : random >> 29 == 5 ? 1 : keys;
		}
		runFrame(a, keys);
		if (!b) {
			continue;
		}
		runFrame(b, keys);
		if (argc > 6 && i % 50 == 49) {
			gbaSaveState(b, state);
			if (!gbaLoadState(b, state, gbaStateSize())) {
				return 2;
			}
		}
		// (a state's clock is split between two counters otherwise than it was)
		bool same = timingCpuTime(a) == timingCpuTime(b);
		if (!same) {
			printf("DIFFERENT frame %d: time\n", i);
		}
		for (size_t p = 0; p < sizeof(parts) / sizeof(*parts); ++p) {
			const uint8_t* const x = (const uint8_t*) a + parts[p].at;
			const uint8_t* const y = (const uint8_t*) b + parts[p].at;
			if (!memcmp(x, y, parts[p].size)) {
				continue;
			}
			size_t at = 0;
			while (x[at] == y[at]) {
				++at;
			}
			printf("%s frame %d: %s+%zX %02X %02X\n", same ? "DIFFERENT" : "  also", i, parts[p].name, at, x[at], y[at]);
			same = false;
		}
		if (!same) {
			printf("  pc %08X %08X time %u %u\n", a->cpu.r[15], b->cpu.r[15], timingCpuTime(a), timingCpuTime(b));
			return 1;
		}
	}
	printf("%s: %d frames, %.3f ms each\n", b ? "same" : "ran", frames, (now() - start) * 1000 / frames);
	free(state);
	gbaDestroy(a);
	if (b) {
		gbaDestroy(b);
	}
	free(rom);
	return 0;
}
