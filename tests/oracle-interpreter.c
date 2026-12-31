/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// arqGBA's own interpreter in mGBA's place, for corefuzz.
#define arq_gbaEmu mgbaEmu
#define ORACLE_CORE CPU_INTERPRETER
#include "oracle-arq_gba.c"
