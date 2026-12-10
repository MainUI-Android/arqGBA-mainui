/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQ_GBA_TESTS_REF_H
#define ARQ_GBA_TESTS_REF_H

// The reference run loop: the exact CPU alone, for the test tools.

struct GBA;

// After a reset, fills the prefetch from where the PC points.
void refReset(struct GBA*);
// Runs instructions one at a time until an event is due, then processes events.
void refRunLoop(struct GBA*);

#endif
