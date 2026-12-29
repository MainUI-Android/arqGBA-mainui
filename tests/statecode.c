/* SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Loads states over loops compiled from RAM, in IWRAM and in EWRAM. A state that holds the same
// instructions keeps the compiled code, even where the word just past a loop differs. One that holds
// another instruction drops the code compiled from that word and no more, and a word that loads keep
// changing comes to be read as the loop runs, so its code stays.
// usage: statecode

#include "gba.h"
#include "cpu/jit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OFFSET = 0x3F8, OTHER = 0x2000 };

// Puts the CPU at the loop at address.
static void enter(struct GBA* gba, uint32_t address) {
	gba->cpu.r[0] = 0;
	gba->cpu.r[15] = address;
	cpuWritePc(gba);
	stepReset(gba);
}

static bool check(uint32_t base) {
	struct GBA* gba = gbaCreate();
	size_t const size = gbaStateSize();
	// The states differ from the first: in the word past the loop, and in the loop's first
	// instruction.
	void* first = malloc(size);
	void* past = malloc(size);
	void* changed = malloc(size);
	bool ok = false;
	if (!gba || !gba->jit || !first || !past || !changed) {
		goto done;
	}

	gbaReset(gba, true);
	uint8_t* const ram = base == 0x03000000 ? gba->iwram : gba->ewram;
	uint32_t const address = base + OFFSET;
	uint32_t const other = base + OTHER;
	static const uint8_t loop[] = {
		1, 0, 0xA0, 0xE3, // mov r0, #1
		0xFD, 0xFF, 0xFF, 0xEA, // b back to mov
	};
	memcpy(ram + OFFSET, loop, sizeof(loop));
	memcpy(ram + OTHER, loop, sizeof(loop));
	enter(gba, other);
	gbaRunPart(gba);
	enter(gba, address);
	gbaSaveState(gba, first);
	ram[OFFSET + sizeof(loop)] = 5;
	gbaSaveState(gba, past);
	ram[OFFSET + sizeof(loop)] = 0;
	ram[OFFSET] = 2;
	enter(gba, address);
	gbaSaveState(gba, changed);
	gbaRunPart(gba);

	if (gba->cpu.r[0] != 2 || !jitCovers(gba, address) || !jitCovers(gba, other)) {
		goto done;
	}
	ram[OFFSET - 4] = 0xFF;
	if (!gbaLoadState(gba, changed, size) || ram[OFFSET - 4] || !jitCovers(gba, address)) {
		goto done;
	}
	if (!gbaLoadState(gba, first, size) || jitCovers(gba, address) || !jitCovers(gba, other)) {
		goto done;
	}
	gbaRunPart(gba);
	if (gba->cpu.r[0] != 1 || !jitCovers(gba, address)) {
		goto done;
	}
	if (!gbaLoadState(gba, past, size) || !jitCovers(gba, address)) {
		goto done;
	}
	for (int i = 0; i < 8; ++i) {
		if (!gbaLoadState(gba, i & 1 ? first : changed, size)) {
			goto done;
		}
		gbaRunPart(gba);
		if (gba->cpu.r[0] != (i & 1 ? 1u : 2u)) {
			goto done;
		}
	}
	ok = gbaLoadState(gba, changed, size) && jitCovers(gba, address) && jitCovers(gba, other);

done:
	free(changed);
	free(past);
	free(first);
	if (gba) {
		gbaDestroy(gba);
	}
	return ok;
}

int main(void) {
	bool const iwram = check(0x03000000);
	bool const ewram = check(0x02000000);
	printf("State load and compiled code: IWRAM %s, EWRAM %s\n", iwram ? "PASS" : "FAIL", ewram ? "PASS" : "FAIL");
	return !(iwram && ewram);
}
