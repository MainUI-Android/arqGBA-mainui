/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "ref.h"

// The reference emulator for the test tools: game-arq_gba.c built around the exact CPU alone.

#define GAME refGame
#define GAME_NAME "REF"
#define RUN_LOOP refRunLoop
#define AFTER_RESET(gba) refReset(gba)
#define TRACE_ENV "REF_TRACE"

#include "game-arq_gba.c"
