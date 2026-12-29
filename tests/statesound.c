/* SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// A state keeps the sound still to be handed to the frontend, and none of what was left in the
// buffer by sound handed over already, which would differ between states of the same machine.
// usage: statesound

#include "gba.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
	struct GBA* gba = gbaCreate();
	size_t const size = gbaStateSize();
	void* first = malloc(size);
	void* second = malloc(size);
	bool ok = false;
	if (!gba || !first || !second) {
		goto done;
	}

	gbaReset(gba, true);
	enum { WAITING = 3 };
	size_t const kept = WAITING * sizeof(gba->audio.out[0]);
	uint8_t* const out = (uint8_t*) gba->audio.out;
	memset(out, 0x11, sizeof(gba->audio.out));
	gba->audio.outCount = WAITING;
	gbaSaveState(gba, first);
	memset(out + kept, 0x22, sizeof(gba->audio.out) - kept);
	gbaSaveState(gba, second);
	if (memcmp(first, second, size)) {
		goto done;
	}
	memset(out, 0, sizeof(gba->audio.out));
	gba->audio.outCount = 0;
	if (!gbaLoadState(gba, first, size) || gba->audio.outCount != WAITING) {
		goto done;
	}
	ok = out[0] == 0x11 && out[kept - 1] == 0x11;

done:
	free(second);
	free(first);
	if (gba) {
		gbaDestroy(gba);
	}
	printf("State and sound handed over: %s\n", ok ? "PASS" : "FAIL");
	return !ok;
}
