/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The reference: the exact CPU alone, without compiled code, for checking the JIT against.

#include "ref.h"

#include "gba.h"

void refReset(struct GBA* gba) {
	stepReset(gba);
}

void refRunLoop(struct GBA* gba) {
	struct CPU* cpu = &gba->cpu;
	uint32_t frame = gba->video.frameCounter;
	while (gba->video.frameCounter == frame && !gba->returnRequested) {
		if (cpu->halted) {
			if (cpu->cycles < cpu->nextEvent) {
				cpu->cycles = cpu->nextEvent;
			}
			processEvents(gba);
			continue;
		}
		stepInstruction(gba);
	}
	gba->returnRequested = false;
}
