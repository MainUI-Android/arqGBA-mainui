/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "gba.h"

#include <string.h>

// The ARM7TDMI's modes and banked registers, CPSR writes and the multiplier's carry are Arqulators'
// (cpu/arm); here are PC writes and reset, which depend on the GBA's wait states, and the recompiler's
// MSR.

#define ARM(name) name
#define ARM_CTX struct GBA*
#define ARM_CPU_TYPE struct CPU
#define ARM_CPU(gba) (&(gba)->cpu)
#include "arm-psr.inc"

// After a write to the PC, for the paths that count a branch as a whole: sets the region code runs
// from, and returns what refilling the pipeline costs.
int32_t cpuWritePc(struct GBA* gba) {
	struct CPU* cpu = &gba->cpu;
	bool thumb = cpu->cpsr & PSR_T;
	uint32_t pc = cpu->r[15] & ~1u;
	memorySetActiveRegion(gba, pc);
	// Code that can't be fetched keeps the wait states of the region before it.
	int region = gba->activeRegion < 0 ? gba->fetchRegion : gba->activeRegion;
	if (thumb) {
		cpu->r[15] = pc + 2;
		return 2 + gba->waitN16[region] + gba->waitS16[region];
	}
	cpu->r[15] = pc + 4;
	return 2 + gba->waitN32[region] + gba->waitS32[region];
}

// Clears the CPU, in System mode at address 0; gbaReset puts it where the BIOS or a game starts.
void cpuReset(struct GBA* gba) {
	struct CPU* cpu = &gba->cpu;
	int8_t overclock = cpu->overclock;
	memset(cpu, 0, sizeof(*cpu));
	cpu->overclock = overclock;
	cpu->mode = MODE_SYSTEM;
	cpu->cpsr = MODE_SYSTEM;
	gba->activeRegion = -1;
	cpuWritePc(gba);
	cpu->cycles = 0;
	cpu->nextEvent = 0;
}

#include "arm-flags.inc"

// An MSR compiled code runs without leaving its registers: value and the packed field mask as
// cpuMsr takes them, with the flags already in the CPSR. Returns 0 once done, for compiled code
// to go on after it, or 1 having done nothing, for the full path (jitHelperSystem) to run it: when it
// switches instruction set, or unmasks IRQs while one is waiting. An interrupt handler's mode
// switches each left their registers and went through the exact CPU's decoder.
uint32_t jitHelperMsrFast(struct GBA* gba, uint32_t value, uint32_t packed) {
	struct CPU* cpu = &gba->cpu;
	if (!(packed & 0x100)) {
		uint32_t const mask = packed & 0xFF0000FF;
		uint32_t const before = cpu->cpsr;
		uint32_t after = before;
		if (mask & ARM_PSR_STATE_MASK) {
			after = (after & ~ARM_PSR_STATE_MASK) | (value & ARM_PSR_STATE_MASK);
		}
		if (cpu->mode != MODE_USER && (mask & ARM_PSR_PRIV_MASK)) {
			after = (after & ~ARM_PSR_PRIV_MASK) | (value & ARM_PSR_PRIV_MASK);
		}
		if (((before ^ after) & PSR_T) || ((before & PSR_I) && !(after & PSR_I) && gba->irq.line)) {
			return 1;
		}
	}
	cpuMsr(gba, value, packed);
	cpu->fetchSeq = true;
	return 0;
}

