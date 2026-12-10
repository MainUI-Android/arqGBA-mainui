/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
// Public libretro input tests with generated ROMs; no game files or BIOS required.
#include "libretro.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s\n", message); exit(1); } ++checks; } while (0)
static const struct retro_core_option_v2_definition* definitions;
static const char* triggers = "fast forward";
static const char* linkAction = "fast forward";
static bool (*updateDisplay)(void);
static bool updated, fast, netplay;
static uint16_t buttons;
static unsigned checks, width, height;
static char l2Label[96];
static char frontendLinkLabels[2][64];

static bool environment(unsigned command, void* data) {
	switch (command) {
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned*) data = 2; return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		definitions = ((struct retro_core_options_v2*) data)->definitions;
		// Frontends copy the labels; changing the core's pointers alone cannot update their menus.
		for (const struct retro_core_option_v2_definition* d = definitions; d->key; ++d) {
			if (!strcmp(d->key, "arq_gba_link_l2")) {
				for (unsigned i = 0; i < 2; ++i) snprintf(frontendLinkLabels[i], sizeof(frontendLinkLabels[i]), "%s", d->values[i].label);
			}
		}
		return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
		updateDisplay = ((struct retro_core_options_update_display_callback*) data)->callback; return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**) data = "/tmp"; return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* v = data;
		v->value = NULL;
		if (!strcmp(v->key, "arq_gba_l2_r2")) v->value = triggers;
		else if (!strcmp(v->key, "arq_gba_link_l2")) v->value = linkAction;
		else if (!strcmp(v->key, "arq_gba_skip_bios")) v->value = "enabled";
		else if (!strcmp(v->key, "arq_gba_bios")) v->value = "open-source";
		else if (!strcmp(v->key, "arq_gba_cpu_core")) v->value = "interpreter";
		else if (!strcmp(v->key, "arq_gba_gb_boot_rom")) v->value = "disabled";
		else for (const struct retro_core_option_v2_definition* d = definitions; d && d->key; ++d) {
			if (!strcmp(d->key, v->key)) { v->value = d->default_value; break; }
		}
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool*) data = updated; updated = false; return true;
	case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: *(int*) data = 3; return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE: *(bool*) data = true; return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: return true;
	case RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE: fast = ((struct retro_fastforwarding_override*) data)->fastforward; return true;
	case RETRO_ENVIRONMENT_GET_FASTFORWARDING: *(bool*) data = fast; return true;
	case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
		*(int*) data = netplay ? RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY : RETRO_SAVESTATE_CONTEXT_NORMAL; return true;
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
		for (const struct retro_input_descriptor* d = data; d->description; ++d) {
			if (d->port == 0 && d->device == RETRO_DEVICE_JOYPAD && d->id == RETRO_DEVICE_ID_JOYPAD_L2) {
				snprintf(l2Label, sizeof(l2Label), "%s", d->description);
			}
		}
		return true;
	case RETRO_ENVIRONMENT_SET_GEOMETRY: {
		const struct retro_game_geometry* g = data;
		width = g->base_width; height = g->base_height; return true;
	}
	default: return false;
	}
}
static void video(const void* data, unsigned w, unsigned h, size_t pitch) { width = w; height = h; }
static void audio(int16_t left, int16_t right) {}
static size_t audioBatch(const int16_t* data, size_t frames) { return frames; }
static void poll(void) {}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id) {
	if (port || device != RETRO_DEVICE_JOYPAD) return 0;
	return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t) buttons : id < 16 && (buttons >> id & 1);
}
static void frame(uint16_t held) { buttons = held; retro_run(); }
static void setTriggers(const char* value) {
	triggers = value; updated = true;
	if (updateDisplay) updateDisplay();
	frame(0);
}

static const struct retro_core_option_v2_definition* definition(const char* key) {
	for (const struct retro_core_option_v2_definition* d = definitions; d && d->key; ++d) {
		if (!strcmp(d->key, key)) return d;
	}
	CHECK(false, "expected option definition");
	return NULL;
}

static void checkLinkLabels(const char* fastLabel, const char* layoutLabel) {
	const struct retro_core_option_v2_definition* d = definition("arq_gba_link_l2");
	CHECK(!strcmp(d->values[0].label, fastLabel), "link fast-forward choice explains its availability");
	CHECK(!strcmp(d->values[1].label, layoutLabel), "link previous-layout choice explains its availability");
	CHECK(!strcmp(frontendLinkLabels[0], fastLabel), "frontend receives the refreshed fast-forward label");
	CHECK(!strcmp(frontendLinkLabels[1], layoutLabel), "frontend receives the refreshed layout label");
	CHECK(!strcmp(d->values[0].value, "fast forward") && !strcmp(d->values[1].value, "previous screens") &&
	      !strcmp(d->default_value, "fast forward"), "link config values and default remain compatible");
}

static void singleConsole(const struct retro_game_info* game, bool advance) {
	const uint16_t l2 = 1 << RETRO_DEVICE_ID_JOYPAD_L2, r2 = 1 << RETRO_DEVICE_ID_JOYPAD_R2, l3 = 1 << RETRO_DEVICE_ID_JOYPAD_L3;
	triggers = "fast forward";
	CHECK(retro_load_game(game), "load generated single-console ROM");
	const struct retro_core_option_v2_definition* d = definition("arq_gba_l2_r2");
	CHECK(!strcmp(d->desc, "L2/R2 Action"), "trigger option names the action being chosen");
	const char* values[] = { "fast forward", "toggle", "turbo", "off" };
	const char* labels[] = { "Fast-Forward (Hold)", "Fast-Forward (Toggle)", "Turbo L/R", "Off" };
	for (unsigned i = 0; i < 4; ++i) {
		CHECK(!strcmp(d->values[i].value, values[i]) && !strcmp(d->values[i].label, labels[i]),
		      "new menu labels preserve existing saved trigger values");
	}
	CHECK(!strcmp(d->default_value, "fast forward"), "default trigger action remains unchanged");
	checkLinkLabels("Fast-Forward", "Previous Layout");
	frame(l2); CHECK(fast, "L2 hold starts fast-forward");
	frame(0); CHECK(!fast, "releasing L2 stops fast-forward");
	frame(r2); CHECK(fast, "R2 hold starts fast-forward");
	setTriggers("off"); frame(l2 | r2); CHECK(!fast, "Off disables held triggers immediately");
	checkLinkLabels("Fast-Forward (Disabled)", "Previous Layout");
	frame(0); frame(l3); CHECK(fast, "L3 can start fast-forward with triggers Off");
	frame(0); frame(l3); CHECK(!fast, "L3 can stop fast-forward with triggers Off"); frame(0);
	setTriggers("toggle"); frame(r2); frame(0); CHECK(fast, "trigger toggle stays on after release");
	checkLinkLabels("Fast-Forward", "Previous Layout");
	setTriggers("off"); CHECK(!fast, "Off clears fast-forward latched by a trigger");
	setTriggers("fast forward"); frame(l3); frame(0); CHECK(fast, "L3 latch starts in hold mode");
	setTriggers("off"); CHECK(fast, "disabling triggers preserves L3's active latch");
	frame(l3); frame(0); CHECK(!fast, "L3 stops the preserved latch");
	setTriggers("toggle"); frame(l3); frame(0); CHECK(fast, "L3 latch starts in trigger-toggle mode");
	setTriggers("off"); CHECK(fast, "Off preserves an L3-owned latch from trigger-toggle mode");
	frame(l3); frame(0); CHECK(!fast, "L3 stops its latch after changing modes");
	setTriggers("toggle"); frame(r2); frame(0); frame(l3); frame(0);
	CHECK(!fast, "L3 stops a trigger-owned latch");
	frame(l3); frame(0); frame(r2); frame(0); CHECK(!fast, "a trigger stops an L3-owned latch");
	if (advance) {
		setTriggers("turbo"); bool pressed = false;
		checkLinkLabels("Fast-Forward (Disabled)", "Previous Layout (Disabled)");
		for (unsigned i = 0; i < 8; ++i) {
			frame(l2 | r2);
			const uint8_t* ram = retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
			CHECK(ram, "GBA fixture has system RAM");
			pressed |= (ram[1] & 3) != 3;
		}
		CHECK(pressed && !fast, "Turbo L/R presses game shoulders without fast-forward");
		setTriggers("off");
		for (unsigned i = 0; i < 8; ++i) {
			frame(l2 | r2);
			const uint8_t* ram = retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
			CHECK((ram[1] & 3) == 3 && !fast, "Off also disables trigger shoulder turbo");
		}
	} else {
		setTriggers("turbo");
		checkLinkLabels("Fast-Forward", "Previous Layout");
	}
	frame(0); retro_unload_game(); CHECK(!fast, "unloading clears fast-forward");
	printf("PASS: %s trigger, L3 and mode-change controls\n", advance ? "GBA" : "GB");
}

int main(void) {
	retro_set_environment(environment); retro_set_video_refresh(video); retro_set_audio_sample(audio);
	retro_set_audio_sample_batch(audioBatch); retro_set_input_poll(poll); retro_set_input_state(input); retro_init();
	uint8_t gba[65536] = { 0 }, gb[32768] = { 0 };
	uint32_t entry = 0xea00002e, code[] = { 0xe59f100c, 0xe59f200c, 0xe1d100b0, 0xe5820000, 0xeafffffc, 0x04000130, 0x02000000 };
	memcpy(gba, &entry, 4); memcpy(gba + 0xc0, code, sizeof(code));
	memcpy(gba + 0xa0, "TRIGGER TEST", 12); memcpy(gba + 0xac, "TST1", 4); gba[0xb2] = 0x96;
	uint8_t sum = 0;
	for (unsigned i = 0xa0; i <= 0xbc; ++i) sum += gba[i];
	gba[0xbd] = -sum - 0x19;
	gb[0x100] = 0xc3; gb[0x101] = 0x50; gb[0x102] = 1; gb[0x150] = 0x18; gb[0x151] = 0xfe;
	for (unsigned i = 0x134; i <= 0x14c; ++i) gb[0x14d] = gb[0x14d] - gb[i] - 1;
	struct retro_game_info games[] = { { "/tmp/arq_gba-trigger-test.gba", gba, sizeof(gba), NULL },
	                                 { "/tmp/arq_gba-trigger-test.gb", gb, sizeof(gb), NULL } };
	singleConsole(&games[0], true); singleConsole(&games[1], false);
	triggers = "off";
	struct retro_game_info linked[] = { games[0], games[0] };
	CHECK(retro_load_game_special(2, linked, 2), "load generated linked GBA ROMs"); frame(0);
	setTriggers("fast forward"); setTriggers("off");
	checkLinkLabels("Fast-Forward (Disabled)", "Previous Layout");
	CHECK(strstr(l2Label, "Previous Layout in Netplay"), "Off's L2 label explains the netplay layout action");
	linkAction = "previous screens"; updated = true;
	if (updateDisplay) updateDisplay();
	frame(0); unsigned localWidth = width, localHeight = height;
	frame(1 << RETRO_DEVICE_ID_JOYPAD_L2);
	CHECK(width != localWidth || height != localHeight, "Off leaves the local Previous Layout choice functional");
	frame(0); frame(1 << RETRO_DEVICE_ID_JOYPAD_R2); frame(0);
	setTriggers("fast forward"); setTriggers("off");
	CHECK(!strcmp(linkAction, "previous screens") && !strcmp(l2Label, "Previous Layout"),
	      "refreshing labels preserves the selected link action");
	netplay = true;
	size_t size = retro_serialize_size(); void* state = malloc(size);
	CHECK(state && retro_serialize(state, size), "simulate frontend requesting a netplay rollback state"); free(state);
	frame(0); unsigned beforeWidth = width, beforeHeight = height;
	frame(1 << RETRO_DEVICE_ID_JOYPAD_L2);
	CHECK((width != beforeWidth || height != beforeHeight) && !fast, "L2 still changes netplay layouts with triggers Off");
	frame(0); frame(1 << RETRO_DEVICE_ID_JOYPAD_R2);
	CHECK(width == beforeWidth && height == beforeHeight && !fast, "R2 changes the netplay layout back");
	frame(0); retro_unload_game(); retro_deinit();
	printf("PASS: linked netplay labels/layout controls; %u checks passed\n", checks);
	return 0;
}
