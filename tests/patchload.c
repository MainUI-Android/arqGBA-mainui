/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
// Public libretro loading tests for #11, with generated ROMs and IPS/UPS/BPS patches only.
#define _GNU_SOURCE
#include "libretro.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s\n", message); exit(1); } } while (0)
static const struct retro_core_option_v2_definition* definitions;
static char directory[] = "/tmp/arq_gba-patchload-XXXXXX", path[4096];
static unsigned warnings, cases;

static void message(const char* text) {
	if (strstr(text, "doesn't fit this game")) ++warnings;
}
static bool environment(unsigned command, void* data) {
	switch (command) {
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned*) data = 2; return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: definitions = ((struct retro_core_options_v2*) data)->definitions; return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**) data = directory; return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* v = data;
		v->value = NULL;
		if (!strcmp(v->key, "arq_gba_skip_bios")) v->value = "enabled";
		else if (!strcmp(v->key, "arq_gba_bios")) v->value = "open-source";
		else if (!strcmp(v->key, "arq_gba_cpu_core")) v->value = "interpreter";
		else if (!strcmp(v->key, "arq_gba_gb_boot_rom")) v->value = "disabled";
		else for (const struct retro_core_option_v2_definition* d = definitions; d && d->key; ++d) {
			if (!strcmp(d->key, v->key)) { v->value = d->default_value; break; }
		}
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool*) data = false; return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: *(int*) data = 3; return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE: *(bool*) data = true; return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		return *(enum retro_pixel_format*) data == RETRO_PIXEL_FORMAT_RGB565 || *(enum retro_pixel_format*) data == RETRO_PIXEL_FORMAT_XRGB8888;
	case RETRO_ENVIRONMENT_SET_MESSAGE: message(((struct retro_message*) data)->msg); return true;
	case RETRO_ENVIRONMENT_SET_MESSAGE_EXT: message(((struct retro_message_ext*) data)->msg); return true;
	default: return false;
	}
}
static void video(const void* data, unsigned width, unsigned height, size_t pitch) {}
static void audio(int16_t left, int16_t right) {}
static size_t audioBatch(const int16_t* data, size_t frames) { return frames; }
static void poll(void) {}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id) { return 0; }
static void writeFile(const char* name, const void* data, size_t size) {
	FILE* f = fopen(name, "wb");
	CHECK(f && fwrite(data, 1, size, f) == size && !fclose(f), "write generated fixture");
}
static void patchFile(const char* suffix, const void* data, size_t size) {
	char file[4096]; snprintf(file, sizeof file, "%s/game.%s", directory, suffix);
	writeFile(file, data, size);
}
static void clearPatches(void) {
	const char* suffixes[] = { "ips", "ips1", "ips2", "ups", "bps" };
	for (unsigned i = 0; i < sizeof suffixes / sizeof *suffixes; ++i) {
		char file[4096]; snprintf(file, sizeof file, "%s/game.%s", directory, suffixes[i]); unlink(file);
	}
}
static void ips(const char* suffix, unsigned offset, uint8_t value) {
	uint8_t patch[] = { 'P','A','T','C','H', offset >> 16, offset >> 8, offset, 0,1, value, 'E','O','F' };
	patchFile(suffix, patch, sizeof patch);
}
static size_t encode(uint8_t* out, uint64_t value) {
	size_t n = 0;
	for (;;) {
		uint8_t byte = value & 0x7f; value >>= 7;
		if (!value) { out[n++] = byte | 0x80; return n; }
		out[n++] = byte; --value;
	}
}
static void crcAppend(uint8_t* patch, size_t* size, uint32_t crc) {
	for (int i = 0; i < 4; ++i) patch[(*size)++] = crc >> (i * 8);
}
static void checkedPatch(const char* kind, const uint8_t* source, size_t size, unsigned offset, uint8_t value) {
	uint8_t patch[128], *target = malloc(size); CHECK(target, "allocate checksum fixture");
	memcpy(target, source, size); target[offset] = value;
	memcpy(patch, !strcmp(kind, "ups") ? "UPS1" : "BPS1", 4); size_t n = 4;
	n += encode(patch + n, size); n += encode(patch + n, size);
	if (!strcmp(kind, "ups")) {
		n += encode(patch + n, offset); patch[n++] = source[offset] ^ value; patch[n++] = 0;
	} else {
		n += encode(patch + n, 0); // metadata
		n += encode(patch + n, (offset - 1) << 2); // source prefix
		n += encode(patch + n, 1); patch[n++] = value; // one target byte
		n += encode(patch + n, (size - offset - 2) << 2); // source suffix
	}
	crcAppend(patch, &n, crc32(0, source, size)); crcAppend(patch, &n, crc32(0, target, size));
	uint32_t crc = crc32(0, patch, n); crcAppend(patch, &n, crc);
	patchFile(kind, patch, n); free(target);
}
static void run(const char* label, const char* name, const uint8_t* data, size_t size, int expected, unsigned expectedWarnings, bool linked) {
	uint32_t before = data ? crc32(0, data, size) : 0;
	retro_init(); warnings = 0;
	struct retro_game_info games[2] = { { name, data, data ? size : 0, NULL }, { name, data, data ? size : 0, NULL } };
	CHECK(linked ? retro_load_game_special(2, games, 2) : retro_load_game(&games[0]), "load generated content");
	for (int frame = 0; frame < 3; ++frame) retro_run();
	const uint8_t* ram = retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
	if (!ram || ram[0] != expected || warnings != expectedWarnings) {
		fprintf(stderr, "FAIL: %s, RAM %02x expected %02x, warnings %u expected %u\n", label, ram ? ram[0] : 0, expected, warnings, expectedWarnings); exit(1);
	}
	CHECK(!data || before == crc32(0, data, size), "frontend buffer remains unchanged");
	retro_unload_game(); retro_deinit(); printf("PASS: %s\n", label); ++cases;
}
int main(void) {
	CHECK(mkdtemp(directory), "create fixture directory"); snprintf(path, sizeof path, "%s/game.gba", directory);
	retro_set_environment(environment); retro_set_video_refresh(video); retro_set_audio_sample(audio); retro_set_audio_sample_batch(audioBatch);
	retro_set_input_poll(poll); retro_set_input_state(input);
	uint8_t rom[65536] = { 0 }, patched[sizeof rom + 1] = { 0 };
	uint32_t entry = 0xea00002e, program[] = { 0xe3a00011, 0xe59f1004, 0xe5810000, 0xeafffffe, 0x02000000 };
	memcpy(rom, &entry, 4); memcpy(rom + 0xc0, program, sizeof program); memcpy(rom + 0xa0, "PATCH TEST  ", 12); memcpy(rom + 0xac, "TST1", 4); rom[0xb2] = 0x96;
	uint8_t sum = 0; for (unsigned i = 0xa0; i <= 0xbc; ++i) sum += rom[i]; rom[0xbd] = -sum - 0x19;
	writeFile(path, rom, sizeof rom);
	run("filename, no patch", path, NULL, 0, 0x11, 0, false);
	run("memory, no patch", path, rom, sizeof rom, 0x11, 0, false);
	ips("ips", 0xc0, 0x22);
	run("filename IPS", path, NULL, 0, 0x22, 0, false);
	run("frontend memory IPS (#11)", path, rom, sizeof rom, 0x22, 0, false);
	memcpy(patched, rom, sizeof rom); patched[0xc0] = 0x22;
	run("frontend-prepatched IPS", path, patched, sizeof rom, 0x22, 0, false);
	patched[0xc0] = 0x33;
	run("preserve other frontend transformations", path, patched, sizeof rom, 0x33, 0, false);
	run("preserve resized frontend content", path, patched, sizeof patched, 0x33, 0, false);
	run("no content path", NULL, rom, sizeof rom, 0x11, 0, false);
	run("empty content path", "", rom, sizeof rom, 0x11, 0, false);
	CHECK(!unlink(path), "remove source, retain sidecar");
	run("memory IPS without readable source ROM", path, rom, sizeof rom, 0x22, 0, false);
	writeFile(path, rom, sizeof rom);
	ips("ips1", 0xc0, 0x33);
	run("numbered IPS chain", path, rom, sizeof rom, 0x33, 0, false);
	patchFile("ips1", "bad patch", 9);
	run("invalid chain rolls back", path, rom, sizeof rom, 0x11, 1, false);
	clearPatches(); patchFile("ips", "bad patch", 9);
	run("invalid IPS preserves content", path, rom, sizeof rom, 0x11, 1, false);
	const char* kinds[] = { "ups", "bps" };
	for (unsigned i = 0; i < 2; ++i) {
		clearPatches(); checkedPatch(kinds[i], rom, sizeof rom, 0xc0, 0x22);
		char label[100]; snprintf(label, sizeof label, "filename %s", kinds[i]); run(label, path, NULL, 0, 0x22, 0, false);
		snprintf(label, sizeof label, "frontend memory %s", kinds[i]); run(label, path, rom, sizeof rom, 0x22, 0, false);
		patched[0xc0] = 0x22; snprintf(label, sizeof label, "already-patched %s has no false warning", kinds[i]); run(label, path, patched, sizeof rom, 0x22, 0, false);
	}
	clearPatches(); ips("ips", 0xc0, 0x22);
	run("linked GBA memory patches", path, rom, sizeof rom, 0x22, 0, true);
	FILE* f = fopen(path, "rb"); uint8_t disk[sizeof rom];
	CHECK(f && fread(disk, 1, sizeof disk, f) == sizeof disk && !fclose(f) && !memcmp(disk, rom, sizeof rom), "source ROM file remains unchanged");
	clearPatches(); unlink(path);
	// Game Boy loading uses the same memory preparation, with a generated 32KB ROM.
	snprintf(path, sizeof path, "%s/game.gb", directory); uint8_t gb[32768] = { 0 };
	gb[0x100] = 0xc3; gb[0x101] = 0x50; gb[0x102] = 1;
	const uint8_t gbCode[] = { 0x3e,0x11, 0xea,0,0xc0, 0x18,0xfe }; memcpy(gb + 0x150, gbCode, sizeof gbCode);
	for (unsigned i = 0x134; i <= 0x14c; ++i) gb[0x14d] = gb[0x14d] - gb[i] - 1;
	writeFile(path, gb, sizeof gb); ips("ips", 0x151, 0x22);
	run("Game Boy frontend memory IPS", path, gb, sizeof gb, 0x22, 0, false);
	clearPatches(); unlink(path); rmdir(directory);
	printf("PASS: %u patch loading cases\n", cases); return 0;
}
