/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#include "core.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

// The Clock options, and the Game Boy Advance cartridge's clock. The core gives that clock its time:
// the device's in Real Time, plus the Clock Offset; the console's own in Game Time and in netplay,
// where every device must read the same. The console's state holds that time, so rollback and loaded
// states bring it along, with the time zone it is shown in: another device may be in another. Fixed
// Start is Game Time from the same moment each time the game is loaded, so what a game does with the
// clock is the same on every run; it has no .rtc file. In Game Time the time is kept beside the save
// as the .rtc file:
// - 4 bytes, "aGBt";
// - 8 bytes, the time without the Clock Offset, in the console's cycles since 1970.
// Game Boy cartridges' clocks are arqGB's, in gb-arq_gb.c, on the same terms.

enum {
	CLOCK_MAGIC = 0,
	CLOCK_TIME = 4,
	CLOCK_SIZE = 12,
	SECOND = 1 << 24,
	FRAME_CYCLES = 280896,
	// Fixed Start's: noon on Wednesday, January 1, 2020, in no zone.
	FIXED_START = 1577880000,
	HOUR = 60 * 60,
};

static bool gameTime;
static bool fixedStart;
// Clock Speed, in percent of the console's time (0 stopped), and Clock Offset, in seconds.
static unsigned percent = 100;
static int64_t offset;
static uint8_t files[MAX_PLAYERS][CLOCK_SIZE];
// Each console's time without the offset, as of its last frame; 0 until its file is read.
static int64_t times[MAX_PLAYERS];

static bool hasClock(int player) {
	return !gameBoy && player < playersHere && gbas[player] && gbas[player]->gpio.devices & HW_RTC;
}

// The device's time, in the console's cycles since 1970.
static int64_t deviceTime(void) {
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	return (int64_t) now.tv_sec * SECOND + (int64_t) now.tv_nsec * SECOND / 1000000000;
}

static int64_t get64(const uint8_t* from) {
	uint64_t value = 0;
	for (int i = 7; i >= 0; --i) {
		value = value << 8 | from[i];
	}
	return (int64_t) value;
}

static void put64(uint8_t* to, int64_t value) {
	for (int i = 0; i < 8; ++i) {
		to[i] = (uint64_t) value >> i * 8;
	}
}

// Seconds the device's zone is ahead of UTC.
long clockLocalOffset(time_t now) {
	struct tm const local = *localtime(&now);
	struct tm const utc = *gmtime(&now);
	int const days = local.tm_year != utc.tm_year ? (local.tm_year > utc.tm_year ? 1 : -1) : local.tm_yday - utc.tm_yday;
	return ((days * 24L + local.tm_hour - utc.tm_hour) * 60 + local.tm_min - utc.tm_min) * 60 + local.tm_sec - utc.tm_sec;
}

// The device's zone at a time, as the console keeps it. Zones change on the quarter hour, so it is
// asked for once in each.
static int16_t zoneAt(int64_t time) {
	static int64_t quarter = -1;
	static int16_t zone;
	int64_t const seconds = time / SECOND;
	if (seconds / (15 * 60) != quarter) {
		quarter = seconds / (15 * 60);
		zone = GPIO_ZONE + clockLocalOffset((time_t) seconds) / 60;
	}
	return zone;
}

// Whether the console keeps the time, rather than the device.
static bool consoleTime(void) {
	return gameTime || netplaySeen;
}

// What a frame moves a console's own clock on.
static int64_t frameTime(void) {
	return (int64_t) FRAME_CYCLES * (gameTime ? percent : 100) / 100;
}

// Starts the clock of a console that has none yet: where its file left it, or else at the device's
// time (Fixed Start's own, with Fixed Start), a frame early, as the next one moves it on. The zone is
// the device's.
static void startClock(int player) {
	int64_t* const kept = &gbas[player]->gpio.rtc.kept;
	int16_t* const zone = &gbas[player]->gpio.rtc.zone;
	if (!times[player]) {
		bool const saved = gameTime && !fixedStart && !memcmp(files[player] + CLOCK_MAGIC, "aGBt", 4);
		times[player] = saved ? get64(files[player] + CLOCK_TIME) : fixedStart ? (int64_t) FIXED_START * SECOND : deviceTime();
	}
	if (!*kept) {
		*kept = times[player] + offset * SECOND - frameTime();
	}
	if (!*zone) {
		*zone = fixedStart ? GPIO_ZONE : zoneAt(*kept);
	}
}

// Before a state is made: one from before the first frame has the clock's time too.
void clockSaving(void) {
	for (int i = 0; i < playersHere; ++i) {
		if (hasClock(i)) {
			startClock(i);
		}
	}
}

// After a state is loaded. In netplay every device loads the same one, so what a state from an older
// version lacks can't come from the device: the time is when the game last asked, and the zone UTC.
void clockLoaded(void) {
	for (int i = 0; netplaySeen && i < playersHere; ++i) {
		if (!hasClock(i)) {
			continue;
		}
		struct Gpio* const hw = &gbas[i]->gpio;
		if (!hw->rtc.kept) {
			hw->rtc.kept = (hw->rtc.lastLatch > 0 ? hw->rtc.lastLatch : (int64_t) FIXED_START) * SECOND;
		}
		if (!hw->rtc.zone) {
			hw->rtc.zone = GPIO_ZONE;
		}
	}
}

void clockFrame(void) {
	if (gameBoy) {
		libretroGbDeviceTime(!consoleTime());
	}
	for (int i = 0; i < playersHere; ++i) {
		if (!hasClock(i)) {
			continue;
		}
		int64_t* const kept = &gbas[i]->gpio.rtc.kept;
		if (!consoleTime()) {
			times[i] = deviceTime();
			*kept = times[i] + offset * SECOND;
			gbas[i]->gpio.rtc.zone = zoneAt(*kept);
		} else {
			startClock(i);
			*kept += frameTime();
			times[i] = *kept - offset * SECOND;
		}
		memcpy(files[i] + CLOCK_MAGIC, "aGBt", 4);
		put64(files[i] + CLOCK_TIME, times[i]);
	}
}

void* clockMemory(int player, size_t* size) {
	*size = gameTime && !fixedStart && hasClock(player) ? CLOCK_SIZE : 0;
	return *size ? files[player] : NULL;
}

void clockForget(void) {
	memset(files, 0, sizeof(files));
	memset(times, 0, sizeof(times));
}

// Game Boy: the clock as a dead battery leaves it, which a game may notice and ask for the time.
// Game Boy Advance: the device's time again (or Fixed Start's), the Clock Offsets back to 0 and Game
// Time from now.
static void resetClock(void) {
	if (gameBoy) {
		notify(libretroGbResetClock() ? "Reset Clock: the clock is cleared, as by a dead battery" : "Reset Clock: this cartridge has no MBC3 clock", 240);
		return;
	}
	struct retro_variable zero = { "arq_gba_clock_days", "0" };
	environment(RETRO_ENVIRONMENT_SET_VARIABLE, &zero);
	zero.key = "arq_gba_clock_hours";
	environment(RETRO_ENVIRONMENT_SET_VARIABLE, &zero);
	offset = 0;
	bool reset = false;
	for (int i = 0; i < playersHere; ++i) {
		if (hasClock(i)) {
			times[i] = fixedStart ? 0 : deviceTime();
			gbas[i]->gpio.rtc.kept = 0;
			gbas[i]->gpio.rtc.zone = 0;
			startClock(i);
			reset = true;
		}
	}
	notify(reset ? fixedStart ? "Reset Clock: the clock is back at its fixed start" : "Reset Clock: the clock is at the device's time" : "Reset Clock: this cartridge has no clock", 240);
}

void readClockOptions(bool act) {
	static const struct OptionChoice speeds[] = {
		{ "stopped", 0 }, { "0.1x", 10 }, { "0.25x", 25 }, { "0.5x", 50 }, { "0.75x", 75 }, { "1x", 100 }, { "1.25x", 125 },
		{ "1.5x", 150 }, { "2x", 200 }, { "3x", 300 }, { "4x", 400 }, { "6x", 600 }, { "10x", 1000 }, { "24x", 2400 }, { "60x", 6000 },
	};
	fixedStart = optionIs(environment, "arq_gba_clock_source", "fixed");
	gameTime = fixedStart || optionIs(environment, "arq_gba_clock_source", "game");
	percent = optionChoice(environment, "arq_gba_clock_speed", speeds, COUNT(speeds), 100);
	const char* days = optionValue(environment, "arq_gba_clock_days");
	const char* hours = optionValue(environment, "arq_gba_clock_hours");
	int64_t const wanted = (int64_t) clampInt(days ? atoi(days) : 0, -30, 30) * 24 * HOUR + (int64_t) clampInt(hours ? atoi(hours) : 0, -23, 23) * HOUR;
	for (int i = 0; consoleTime() && i < playersHere; ++i) {
		if (hasClock(i) && gbas[i]->gpio.rtc.kept) {
			gbas[i]->gpio.rtc.kept += (wanted - offset) * SECOND;
		}
	}
	offset = wanted;
	libretroGbSetClock(gameTime, percent, offset);
	// Reset Clock acts once, when Allow Clock Reset is on, which then goes back to Off.
	if (optionIs(environment, "arq_gba_clock_reset", "reset")) {
		struct retro_variable no = { "arq_gba_clock_reset", "no" };
		environment(RETRO_ENVIRONMENT_SET_VARIABLE, &no);
		if (act && optionIs(environment, "arq_gba_clock_reset_allowed", "enabled")) {
			resetClock();
			struct retro_variable off = { "arq_gba_clock_reset_allowed", "disabled" };
			environment(RETRO_ENVIRONMENT_SET_VARIABLE, &off);
			showOptions();
		}
	}
}
