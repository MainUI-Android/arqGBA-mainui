/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQ_GBA_DECODE_H
#define ARQ_GBA_DECODE_H

// The instruction decoder is Arqulators' (cpu/arm), with the Wii U Virtual Console's calls let by.

#include "arm.h"

void decodeArm(struct Inst*, uint32_t address, uint32_t opcode);
void decodeThumb(struct Inst*, uint32_t address, uint16_t opcode);

bool instEndsBlock(const struct Inst*);

#endif
