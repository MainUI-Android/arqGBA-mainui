/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// When the BIOS gives the game control: the machine's clock, counted from reset, at the first
// instruction run from the cartridge. arqGBA's BIOS is to do it on the cycle the reference does. Its
// last wait reads VCOUNT every 7 cycles, so a change to the code before it, such as a new splash, can
// move that by up to 6 cycles (BOOT_PHASE in bios/start.s), which a game's sound then shows.
//
// bioshandoff game.gba [bios.bin]
// It needs a game, any one: a cartridge without the logo is started with no BIOS at all (gbaReset).
// With a BIOS file it measures that BIOS in place of arqGBA's. It fails unless the cycle is the
// reference's.
#include "gba.h"
#include "cpu/jit.h"

#include <stdio.h>
#include <stdlib.h>

// The reference's, as this tool measures it with a game.
#define REFERENCE_CYCLES 75997993u

static bool stopped;

static void stop(struct GBA* gba, void* context, uint32_t late) {
	stopped = true;
	gba->returnRequested = true;
}

static int64_t fixedTime(void* context) {
	return 1700000000;
}

static void* readFile(const char* path, size_t* size) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	*size = (size_t) ftell(f);
	rewind(f);
	void* data = malloc(*size ? *size : 1);
	if (data && fread(data, 1, *size, f) != *size) {
		free(data);
		data = NULL;
	}
	fclose(f);
	return data;
}

int main(int argc, char** argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: bioshandoff game.gba [bios.bin]\n");
		return 2;
	}
	size_t romSize;
	const uint8_t* rom = readFile(argv[1], &romSize);
	if (!rom) {
		fprintf(stderr, "%s: can't read\n", argv[1]);
		return 2;
	}
	const uint8_t* bios = arq_gbaBios;
	if (argc > 2) {
		size_t biosSize;
		bios = readFile(argv[2], &biosSize);
		if (!bios || biosSize != SIZE_BIOS) {
			fprintf(stderr, "%s: not a BIOS of %d bytes\n", argv[2], SIZE_BIOS);
			return 2;
		}
	}
	struct GBA* gba = gbaCreate();
	if (!gba) {
		return 2;
	}
	gbaLoadBios(gba, bios, SIZE_BIOS);
	gbaLoadRom(gba, rom, romSize);
	gba->gpio.clock = fixedTime;
	// The exact interpreter, an instruction at a time.
	gbaSetCpuCore(gba, CPU_INTERPRETER);
	gbaReset(gba, false);
	if (gba->cpu.r[15] >> 24 == 0x08) {
		printf("the game was started without the BIOS: its logo isn't right\n");
		return 2;
	}
	uint32_t start = gba->timing.masterCycles + gba->cpu.cycles;
	uint32_t cycles = 0;
	// A minute of the machine's time: no BIOS takes a tenth of it.
	while (cycles < 60u * 16777216 && gba->cpu.r[15] >> 24 != 0x08) {
		struct Event event = { .callback = stop, .priority = 0x100, .endsRun = true };
		timingSchedule(gba, &event, 1);
		stopped = false;
		while (!stopped) {
			jitRunLoop(gba);
		}
		timingDeschedule(gba, &event);
		cycles = gba->timing.masterCycles + gba->cpu.cycles - start;
	}
	if (gba->cpu.r[15] >> 24 != 0x08) {
		printf("the BIOS never started the game\n");
		return 1;
	}
	// A frame is 228 lines of 1232 cycles.
	printf("the game starts %u cycles after reset, on line %u of frame %u: %s\n", cycles, cycles % 280896 / 1232, cycles / 280896,
		cycles == REFERENCE_CYCLES ? "the reference's cycle" : "NOT the reference's cycle");
	if (cycles != REFERENCE_CYCLES) {
		printf("the reference's is %u, %d cycles from this\n", REFERENCE_CYCLES, (int) (REFERENCE_CYCLES - cycles));
	}
	return cycles == REFERENCE_CYCLES ? 0 : 1;
}
