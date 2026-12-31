/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The emulator without a recompiler, for CPUs that have no backend: every instruction runs on the exact
// CPU, and the recompiler's hooks do nothing.

#include "gba.h"

bool jitInit(struct GBA* gba) {
	return true;
}

void jitDeinit(struct GBA* gba) {
}

// Runs the exact CPU until the frame ends or a frontend asks for control back.
void jitRunLoop(struct GBA* gba) {
	leanRunLoop(gba);
}

void jitSetCore(struct GBA* gba, enum CpuCore core) {
}

void jitInvalidate(struct GBA* gba, uint32_t address, uint32_t size) {
}

void jitCodeWritten(struct GBA* gba, uint32_t address, int size) {
}

bool jitCovers(struct GBA* gba, uint32_t address) {
	return false;
}

void jitSyncPc(struct GBA* gba) {
}

int32_t jitFetchGap(struct GBA* gba) {
	return -1;
}

void jitWaitstatesChanged(struct GBA* gba, int32_t gap) {
}

void jitFlush(struct GBA* gba) {
}

void jitRomChanged(struct GBA* gba) {
}

void jitWorkRamWaitsChanged(struct GBA* gba) {
}

void jitForgetRewrites(struct GBA* gba) {
}

void jitStateLoaded(struct GBA* gba, bool codeChanged) {
}

void jitIdleRead(struct GBA* gba, uint32_t address, int size, uint32_t value) {
}

void jitIdleWrite(struct GBA* gba, uint32_t address, uint32_t value, int size) {
}
