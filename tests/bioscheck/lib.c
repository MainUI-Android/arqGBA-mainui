/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
// What the compiler may call for copies and clears of local arrays.
#include <stddef.h>

void* memcpy(void* dest, const void* src, size_t n) {
	unsigned char* d = dest;
	const unsigned char* s = src;
	while (n--) {
		*d++ = *s++;
	}
	return dest;
}

void* memset(void* dest, int c, size_t n) {
	unsigned char* d = dest;
	while (n--) {
		*d++ = c;
	}
	return dest;
}
