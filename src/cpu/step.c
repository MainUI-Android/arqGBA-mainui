/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The exact CPU is Arqulators' (cpu/arm), on the GBA's bus: each access moves the clock on by its
// own cycles, and events due by then happen before it reads or writes. Compiled code runs where no
// event can fall inside it; this CPU runs the instructions around events.

#include "decode.h"
#include "gba.h"
#include "jit-internal.h"

#include <stdio.h>
#include <stdlib.h>

#define ARM(name) name
#define ARM_CTX struct GBA*
#define ARM_CPU_TYPE struct CPU
#define ARM_CPU(gba) (&(gba)->cpu)
#define ARM_READ busRead
#define ARM_WRITE busWrite
#define ARM_FETCH busFetch
#define ARM_IDLE busIdle
#define ARM_CODE16 codeFetch16
#define ARM_CODE32 codeFetch32
#define ARM_JUMPED memorySetActiveRegion
// Unless the cartridge's prefetcher already holds the code.
#define ARM_FETCH_NEEDED(gba, pc, thumb) ((pc >> 24) < REGION_ROM0 || (pc >> 24) > REGION_ROM2_EX || !busRefillCartridge(gba, pc, thumb))
// SRAM is a byte bus: its words aren't aligned.
#define ARM_BLOCK_ADDRESS(gba, address) ((address >> 24) < REGION_SRAM ? address & ~3u : address)
#define ARM_IRQ_LINE(gba) ((gba)->irq.line)
// For the recompiler: where the interrupted code carries on.
#define ARM_IRQ_TAKEN(gba, returnPc) \
	do { \
		if ((gba)->jit) { \
			(gba)->jit->irqReturn = (returnPc); \
		} \
	} while (0)
#define ARM_STEP_HOOK(gba) \
	do { \
		if ((gba)->traceFile) { \
			stepTrace(gba); \
		} \
	} while (0)
// A cheat cartridge's trigger (see fcd.c), which changes what the CPU reads from there.
#define ARM_STEP_TRAP(gba, pc) \
	do { \
		if ((gba)->cartTrapped) { \
			uint32_t const at = pc; \
			if ((at >> 24) >= REGION_ROM0 && (at >> 24) <= REGION_ROM2_EX && (at & (SIZE_ROM - 1)) == (gba)->cartTrapAt) { \
				fcdTrap(gba); \
				stepRefetch(gba); \
			} \
		} \
	} while (0)
#include "arm-step.inc"

// For debugging: writes the PC and time of each instruction stepped, from a given PC or time
// onwards (TRACE_FROM, TRACE_TIME), for TRACE_COUNT instructions.
void stepTraceOpen(struct GBA* gba, const char* path) {
	gba->traceFile = fopen(path, "w");
	gba->traceFromPc = getenv("TRACE_FROM") ? strtoul(getenv("TRACE_FROM"), NULL, 16) : ~0u;
	gba->traceFromTime = getenv("TRACE_TIME") ? (int32_t) strtoul(getenv("TRACE_TIME"), NULL, 10) : 0;
	gba->traceLeft = getenv("TRACE_COUNT") ? atol(getenv("TRACE_COUNT")) : 1000000;
	gba->tracing = !getenv("TRACE_FROM") && !getenv("TRACE_TIME");
}

void stepTrace(struct GBA* gba) {
	if (!gba->traceFile || !gba->traceLeft) {
		return;
	}
	struct CPU* cpu = &gba->cpu;
	uint32_t pc = cpu->r[15] - ((cpu->cpsr & PSR_T) ? 2 : 4);
	int32_t now = timingCurrentTime(gba);
	if (pc == gba->traceFromPc || (gba->traceFromTime && now - gba->traceFromTime >= 0)) {
		gba->tracing = true;
	}
	if (gba->tracing) {
		fprintf(gba->traceFile, "%08X %u\n", pc, (uint32_t) now);
		if (!--gba->traceLeft) {
			fclose(gba->traceFile);
			gba->traceFile = NULL;
		}
	}
}

#include "arm-run.inc"
