/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The core's options: what they are, given to the frontend; their values, as the frontend has them;
// and which of them show, for the game loaded and the Link Mode chosen. libretro.c's readOptions
// takes their values in.

#include "core.h"
#include "gba.h"
#include "lcd.h"
#include "link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct retro_core_options_v2* coreOptions;
// Which options were last shown, once set.
static bool optionsShown[128];
static bool optionsShownSet;

static void fillTurboPeriods(struct retro_core_option_v2_definition* definitions) {
	static char periods[TURBO_MOST - TURBO_FEWEST + 1][4];
	static char labels[TURBO_MOST - TURBO_FEWEST + 1][12];
	for (; definitions->key && strcmp(definitions->key, "arq_gba_turbo_period"); ++definitions) {
	}
	for (size_t i = 0; definitions->key && i < COUNT(periods); ++i) {
		snprintf(periods[i], sizeof(periods[i]), "%d", TURBO_FEWEST + (int) i);
		snprintf(labels[i], sizeof(labels[i]), "%d frames", TURBO_FEWEST + (int) i);
		definitions->values[i] = (struct retro_core_option_value) { periods[i], labels[i] };
	}
}

// Custom Screen Size's hundreds: 1 to 40.
static void fillScreenSizes(struct retro_core_option_v2_definition* definitions) {
	static char values[40][4];
	static char labels[40][8];
	for (; definitions->key; ++definitions) {
		if (strcmp(definitions->key, "arq_gba_lcd_width_hundreds") && strcmp(definitions->key, "arq_gba_lcd_height_hundreds")) {
			continue;
		}
		for (int v = 1; v <= 40; ++v) {
			snprintf(values[v - 1], sizeof(values[v - 1]), "%d", v);
			snprintf(labels[v - 1], sizeof(labels[v - 1]), "%d00", v);
			definitions->values[v - 1] = (struct retro_core_option_value) { values[v - 1], labels[v - 1] };
		}
		definitions->values[40] = (struct retro_core_option_value) { NULL, NULL };
	}
}

// Clock Offset's choices: -30 to 30 days, and -23 to 23 hours.
static void fillClockOffsets(struct retro_core_option_v2_definition* definitions) {
	static char values[61 + 47][4];
	static char labels[61 + 47][12];
	int n = 0;
	for (; definitions->key; ++definitions) {
		bool const days = !strcmp(definitions->key, "arq_gba_clock_days");
		if (!days && strcmp(definitions->key, "arq_gba_clock_hours")) {
			continue;
		}
		int const most = days ? 30 : 23;
		for (int i = 0; i <= 2 * most; ++i, ++n) {
			int const value = i - most;
			snprintf(values[n], sizeof(values[n]), "%d", value);
			snprintf(labels[n], sizeof(labels[n]), "%+d %s%s", value, days ? "day" : "hour", abs(value) == 1 ? "" : "s");
			definitions->values[i] = (struct retro_core_option_value) { values[n], value ? labels[n] : "0" };
		}
		definitions->values[2 * most + 1] = (struct retro_core_option_value) { NULL, NULL };
	}
}

// Keys and values match saved configurations; labels are what the menu shows. showOptions hides
// the options that do nothing for the game and Link Mode. The sections and their order are
// Arqulators' (docs/OPTIONS.md), the same in every arq emulator.
// A layer's switch under Layer Selection, and a sound channel's under Channel Selection
#define LAYER_OPTION(key, name, info) \
	{ "arq_gba_layer_" key, name, NULL, info, NULL, "advanced", { { "shown", "Shown" }, { "hidden", "Hidden" }, { NULL, NULL } }, "shown" }
#define CHANNEL_OPTION(key, name, info) \
	{ "arq_gba_channel_" key, name, NULL, info, NULL, "advanced", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" }

static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_gba_bios", "BIOS", NULL,
	  "Nintendo's gba_bios.bin from the system folder, else arqGBA's own. Applies on Restart.",
	  NULL, "system",
	  { { "nintendo", "Nintendo's (System Folder)" }, { "open-source", "arqGBA's (Built In)" }, { NULL, NULL } }, "nintendo" },
	{ "arq_gba_skip_bios", "Skip BIOS Intro", NULL, "Starts games without the BIOS intro.", NULL, "system",
	  { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_gb_model", "Game Boy Model", NULL,
	  "The console Game Boy games run on. On the Advance, L or R stretches the picture. Applies on Restart.",
	  NULL, "system",
	  { { "Auto", NULL }, { "Game Boy", NULL }, { "Game Boy Pocket", "Game Boy Pocket / Light" }, { "Game Boy Color", NULL }, { "Game Boy Advance", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_gba_gb_boot_rom", "Game Boy Boot ROM", NULL,
	  "The start-up logo: Nintendo's boot ROM (else arqGBA's), arqGBA's, or none. Applies on Restart.",
	  NULL, "system",
	  { { "enabled", "Nintendo's (System Folder)" }, { "open-source", "arqGBA's (Built In)" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_gba_cpu_core", "CPU Emulation", NULL,
	  "Recompiler: fastest. Block Interpreter: a little slower, without generated code, as on systems "
	  "that don't allow it. Interpreter: one instruction at a time; slowest. All give the same timing "
	  "and results.",
	  NULL, "system", { { "recompiler", "Recompiler" }, { "blocks", "Block Interpreter" }, { "interpreter", "Interpreter" }, { NULL, NULL } }, "recompiler" },
	{ "arq_gba_cpu_clock", "CPU Clock", NULL,
	  "A faster console CPU: less slowdown. Game speed and music stay the same.",
	  NULL, "system",
	  { { "25", "25%" }, { "50", "50%" }, { "75", "75%" }, { "100", "100%" }, { "125", "125%" }, { "150", "150%" },
	    { "175", "175%" }, { "200", "200%" }, { "225", "225%" }, { "250", "250%" }, { "275", "275%" }, { "300", "300%" },
	    { "325", "325%" }, { "350", "350%" }, { "375", "375%" }, { "400", "400%" }, { NULL, NULL } }, "100" },
	{ "arq_gba_cpu_clock_boot", "CPU Clock During Boot", NULL,
	  "100%: the BIOS intro or boot logo runs at normal speed, and CPU Clock applies once the game starts. "
	  "CPU Clock: from power-on.",
	  NULL, "system",
	  { { "stock", "100%" }, { "clock", "CPU Clock" }, { NULL, NULL } }, "stock" },
	{ "arq_gba_megaduck_laptop", "Mega Duck Laptop", NULL,
	  "The Super QuiQue or Super Junior laptop's keyboard, clock, printer and speech, on the link port. Auto: for its system ROM and cartridges (.md0). Applies on Restart.",
	  NULL, "system",
	  { { "auto", "Auto" }, { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "auto" },
	{ "arq_gba_megaduck_printer", "Mega Duck Laptop Printer", NULL,
	  "The printer on the laptop: prints are saved as pictures in the save folder. Applies on Restart.",
	  NULL, "system",
	  { { "two pass", "Two Pass" }, { "one pass", "One Pass" }, { "none", "None" }, { NULL, NULL } }, "two pass" },
	{ "arq_gba_megaduck_speech", "Mega Duck Laptop Speech", NULL,
	  "The laptop's spoken phrases, from megaduck_laptop_speech_spanish_1.wav to _6 (or _german_) in the system folder. Applies on Restart.",
	  NULL, "system",
	  { { "spanish", "Spanish (Super QuiQue)" }, { "german", "German (Super Junior)" }, { NULL, NULL } }, "spanish" },
	{ "arq_gba_clock_source", "Clock Source", "Source",
	  "Real Time: the device's clock. Game Time: a clock of the game's own that runs only while the game runs. "
	  "Fixed Start: Game Time, but from noon on January 1, 2020 each time the game is loaded, so repeated runs match.",
	  NULL, "system_clock",
	  { { "real", "Real Time" }, { "game", "Game Time" }, { "fixed", "Fixed Start" }, { NULL, NULL } }, "real" },
	{ "arq_gba_clock_speed", "Clock Speed", "Speed",
	  "How fast Game Time runs compared to the console's own time.",
	  NULL, "system_clock",
	  { { "stopped", "Stopped" }, { "0.1x", "0.1x" }, { "0.25x", "0.25x" }, { "0.5x", "0.5x" }, { "0.75x", "0.75x" }, { "1x", "1x" },
	    { "1.25x", "1.25x" }, { "1.5x", "1.5x" }, { "2x", "2x" }, { "3x", "3x" }, { "4x", "4x" }, { "6x", "6x" }, { "10x", "10x" },
	    { "24x", "24x (a day an hour)" }, { "60x", "60x (an hour a minute)" }, { NULL, NULL } }, "1x" },
	{ "arq_gba_clock_days", "Clock Offset: Days", "Offset: Days",
	  "Moves the clock forwards or back. Moving it back can pause daily events until the clock catches up.",
	  NULL, "system_clock", { { NULL, NULL } }, "0" },
	{ "arq_gba_clock_hours", "Clock Offset: Hours", "Offset: Hours",
	  "Moves the clock forwards or back by hours.",
	  NULL, "system_clock", { { NULL, NULL } }, "0" },
	{ "arq_gba_clock_reset_allowed", "Allow Clock Reset", "Allow Reset",
	  "Shows Reset Clock. Turns itself off after a reset.",
	  NULL, "system_clock",
	  { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_clock_reset", "Reset Clock", "Reset",
	  "Game Boy: clears the clock as a dead battery would, and games that check ask for the time. GBA: back to the device's time, offsets at 0.",
	  NULL, "system_clock",
	  { { "no", "Off" }, { "reset", "Reset" }, { NULL, NULL } }, "no" },
	{ "arq_gba_threaded_video", "Threaded Video", NULL,
	  "Draws on a second CPU core for speed. Auto does where the device has more than one core. One "
	  "Frame Late is faster but a frame behind. Off with HD Affine Backgrounds.",
	  NULL, "system_performance",
	  { { "disabled", "Off" }, { "auto", "Auto" }, { "enabled", "On" }, { "one frame late", "One Frame Late" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_video_threads", "Video Threads", NULL,
	  "Threads drawing with Threaded Video. Two split the lines: faster in most games, slower in a few, and "
	  "use another CPU core.",
	  NULL, "system_performance", { { "1", NULL }, { "2", NULL }, { NULL, NULL } }, "1" },
	{ "arq_gba_batched_drawing", "Batched Drawing", NULL,
	  "With Threaded Video off, draws a frame's lines together instead of one at a time. Faster in "
	  "demanding scenes on small CPU cores, a little slower in others. The picture is the same. Not with "
	  "HD Affine Backgrounds or linked consoles.",
	  NULL, "system_performance", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_threaded_audio", "Threaded Audio", NULL,
	  "Mixes the sound on another CPU core for speed. The sound is the same.", NULL, "system_performance",
	  { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_frame_skip", "Frame Skip", NULL,
	  "Skips drawing frames to keep up: Auto when sound is about to run short, or this many after each "
	  "frame shown. Not in netplay.",
	  NULL, "system_performance", { { "disabled", "Off" }, { "auto", "Auto" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_fast_forward_skip", "Fast-Forward Skip", NULL,
	  "While fast-forwarding, skips drawing frames the frontend won't show, for speed. GBA only; not in "
	  "netplay.",
	  NULL, "system_performance", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "enabled" },
	{ "arq_gba_lcd_threads", "LCD Effect Threads", NULL,
	  "CPU cores for the LCD effects. Auto leaves one core free.",
	  NULL, "system_performance", { { "auto", "Auto" }, { "1", "1" }, { "2", "2" }, { "3", "3" }, { "4", "4" }, { NULL, NULL } }, "auto" },
	{ "arq_gba_low_memory", "Low Memory", NULL,
	  "Uses less memory for the game. Max saves the most, but opening a zipped game can delete an unzipped "
	  "copy beside it. Applies when a game is opened.",
	  NULL, "system_performance",
	  { { "disabled", "Off" }, { "enabled", "On" }, { "unzipped", "Max (Unzipped Only)" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_fast_flash_saves", "Fast Flash Saves", NULL,
	  "Skips the per-byte timeout in Nintendo's flash save code, so saving doesn't slow the game. Saves are "
	  "identical. Applies on next load; every netplay player needs the same setting.",
	  NULL, "system_performance", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_hd_affine", "HD Affine Backgrounds", NULL,
	  "Draws rotating and scaling backgrounds (tracks, world maps, perspective floors) at 2x to 8x "
	  "resolution, like bsnes's HD Mode 7. Costs speed; 5x and up need a fast computer. In RetroArch, above "
	  "4x (2x on 32-bit ARM) applies the next time the game starts. Turns Threaded Video off. Not with "
	  "linked consoles; hidden while LCD Scale is on.",
	  NULL, "video",
	  { { "disabled", "Off" }, { "2", "2x" }, { "3", "3x" }, { "4", "4x" }, { "5", "5x" }, { "6", "6x" }, { "7", "7x" }, { "8", "8x" },
	    { NULL, NULL } },
	  "disabled" },
	{ "arq_gba_color_correction", "GBA Color Correction", NULL, "Darker, softer colors, as the GBA's screen showed them. Costs a little speed.", NULL, "video",
	  { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_gb_color_correction", "Game Boy Color Correction", NULL,
	  "Colors as the Game Boy Color's screen showed them.", NULL, "video",
	  { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_gb_screen", "Game Boy Screen", NULL,
	  "Original Game Boy colors: grays, or the first model's, the Pocket's or the Light's (backlit).", NULL, "video",
	  { { "grayscale", "Grayscale" }, { "measured", "Game Boy" }, { "pocket measured", "Game Boy Pocket" }, { "light", "Game Boy Light (Backlit)" }, { NULL, NULL } },
	  "grayscale" },
	{ "arq_gba_gb_contrast", "Game Boy Contrast", NULL,
	  "The original Game Boy's contrast wheel. The right stick turns it; R3 resets it to 50%.", NULL, "video",
	  { { "-5", "0%" }, { "-4", "10%" }, { "-3", "20%" }, { "-2", "30%" }, { "-1", "40%" }, { "0", "50%" },
	    { "1", "60%" }, { "2", "70%" }, { "3", "80%" }, { "4", "90%" }, { "5", "100%" }, { NULL, NULL } }, "0" },
	{ "arq_gba_gb_advance_border", "Game Boy on GBA: Border", NULL,
	  "On the Advance model: just the game, or the game with the black border around it.", NULL, "video",
	  { { "cropped", "Cropped" }, { "shown", "Shown" }, { NULL, NULL } }, "cropped" },
	{ "arq_gba_gb_advance_panel", "Game Boy on GBA: Screen", NULL,
	  "On the Advance model: the colors and screen effects of the Advance's screen or the Color's.",
	  NULL, "video", { { "advance", "Game Boy Advance" }, { "color", "Game Boy Color" }, { NULL, NULL } }, "advance" },
	{ "arq_gba_lcd_effects", "LCD Effects", "All Effects",
	  "Turns the effects below on or off together. Each one keeps its setting.",
	  NULL, "video_lcd", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_lcd_ghosting", "LCD Ghosting", "Ghosting",
	  "Changes fade in over a few frames, as on the consoles' slow LCDs. Flickering sprites need it.",
	  NULL, "video_lcd", { { "disabled", "Off" }, { "25", "25%" }, { "half", "50%" }, { "75", "75%" }, { "enabled", "100%" }, { NULL, NULL } },
	  "disabled" },
	{ "arq_gba_lcd_interleave", "Interlaced Rows", NULL,
	  "The Color's and Advance's screens update every other row each frame. With LCD Ghosting, updated rows fade faster.",
	  NULL, "video_lcd", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_lcd_grid", "LCD Scale", "Scale",
	  "Draws the picture larger, with room for Pixel Gaps, LCD Subpixels and the pixel shadow. Fit Screen "
	  "uses the screen's own size. Turns HD Affine Backgrounds off. In RetroArch, above 4x (2x on 32-bit "
	  "ARM) applies the next time the game starts.",
	  NULL, "video_lcd",
	  { { "disabled", "Off" }, { "fit", "Fit Screen" }, { "2", "2x" }, { "2.5", "2.5x" }, { "3", "3x" }, { "3.5", "3.5x" }, { "4", "4x" }, { "4.5", "4.5x" },
	    { "5", "5x" }, { "5.5", "5.5x" }, { "6", "6x" }, { "6.5", "6.5x" }, { "7", "7x" }, { "7.5", "7.5x" }, { "8", "8x" }, { NULL, NULL } },
	  "disabled" },
	{ "arq_gba_lcd_screen", "Screen Size", NULL,
	  "The size Fit Screen draws at, for pixel-perfect output. Auto: the window or display size, else "
	  "1280x720.",
	  NULL, "video_lcd",
	  { { "auto", "Auto" }, { "480x320", "480x320" }, { "640x480", "640x480" }, { "720x480", "720x480" }, { "720x720", "720x720" },
	    { "800x480", "800x480" }, { "854x480", "854x480" }, { "960x544", "960x544" }, { "960x640", "960x640" }, { "1024x600", "1024x600" },
	    { "1024x768", "1024x768" }, { "1240x1080", "1240x1080" }, { "1280x720", "1280x720" }, { "1280x800", "1280x800" },
	    { "1280x960", "1280x960" }, { "1334x750", "1334x750" }, { "1600x900", "1600x900" }, { "1920x1080", "1920x1080" },
	    { "1920x1152", "1920x1152" }, { "1920x1200", "1920x1200" }, { "2400x1080", "2400x1080" }, { "2560x1440", "2560x1440" },
	    { "3840x2160", "3840x2160" }, { "custom", "Custom" }, { NULL, NULL } },
	  "auto" },
	{ "arq_gba_lcd_width_hundreds", "Custom Width (Hundreds)", NULL,
	  "Custom width: hundreds.", NULL, "video_lcd", { { NULL, NULL } }, "12" },
	{ "arq_gba_lcd_width_tens", "Custom Width (Tens)", NULL,
	  "Custom width: tens.", NULL, "video_lcd",
	  { { "0", "+0" }, { "10", "+10" }, { "20", "+20" }, { "30", "+30" }, { "40", "+40" }, { "50", "+50" }, { "60", "+60" }, { "70", "+70" }, { "80", "+80" }, { "90", "+90" }, { NULL, NULL } }, "80" },
	{ "arq_gba_lcd_width_ones", "Custom Width (Ones)", NULL,
	  "Custom width: ones. Screens are an even number of pixels.", NULL, "video_lcd",
	  { { "0", "+0" }, { "2", "+2" }, { "4", "+4" }, { "6", "+6" }, { "8", "+8" }, { NULL, NULL } }, "0" },
	{ "arq_gba_lcd_height_hundreds", "Custom Height (Hundreds)", NULL,
	  "Custom height: hundreds.", NULL, "video_lcd", { { NULL, NULL } }, "7" },
	{ "arq_gba_lcd_height_tens", "Custom Height (Tens)", NULL,
	  "Custom height: tens.", NULL, "video_lcd",
	  { { "0", "+0" }, { "10", "+10" }, { "20", "+20" }, { "30", "+30" }, { "40", "+40" }, { "50", "+50" }, { "60", "+60" }, { "70", "+70" }, { "80", "+80" }, { "90", "+90" }, { NULL, NULL } }, "20" },
	{ "arq_gba_lcd_height_ones", "Custom Height (Ones)", NULL,
	  "Custom height: ones. Screens are an even number of pixels.", NULL, "video_lcd",
	  { { "0", "+0" }, { "2", "+2" }, { "4", "+4" }, { "6", "+6" }, { "8", "+8" }, { NULL, NULL } }, "0" },
	{ "arq_gba_lcd_gaps", "Pixel Gaps", NULL,
	  "The gaps between the screen's pixels. Leave off with arqGBA's LCD shaders.",
	  NULL, "video_lcd", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_lcd_subpixels", "LCD Subpixels", "Subpixels",
	  "The red, green and blue stripes in each pixel of the Color's and Advance's screens. 100% is the stripes alone.",
	  NULL, "video_lcd",
	  { { "0", "Off" }, { "10", "10%" }, { "20", "20%" }, { "30", "30%" }, { "40", "40%" }, { "50", "50%" }, { "60", "60%" }, { "70", "70%" },
	    { "80", "80%" }, { "90", "90%" }, { "100", "100%" }, { NULL, NULL } },
	  "0" },
	{ "arq_gba_lcd_shadow", "Game Boy Pixel Shadow", NULL,
	  "Which way the Game Boy's and Pocket's pixels cast a shadow, or Off.",
	  NULL, "video_lcd",
	  { { "off", "Off" }, { "up", "Up" }, { "up right", "Up Right" }, { "right", "Right" }, { "down right", "Down Right" }, { "down", "Down" },
	    { "down left", "Down Left" }, { "left", "Left" }, { "up left", "Up Left" }, { NULL, NULL } },
	  "off" },
	{ "arq_gba_lcd_shadow_distance", "Game Boy Pixel Shadow Distance", NULL,
	  "How far the pixel shadow falls, in pixels. In the app, also how far tilting the device moves it.",
	  NULL, "video_lcd",
	  { { "0.5", "0.5" }, { "1.0", "1" }, { "1.5", "1.5" }, { "2.0", "2" }, { "2.5", "2.5" }, { NULL, NULL } },
	  "1.5" },
	{ "arq_gba_gba_audio_output", "GBA Audio Output", NULL,
	  "Speaker or Headphones: the console's real output, with its lower bit depth and the capacitor that "
	  "cuts deep bass (below about 200 Hz on the speaker, 70 Hz on headphones). Also for Game Boy games on "
	  "a GBA. Off: full bit depth and bass. In netplay every player gets the console's bit depth.",
	  NULL, "audio", { { "speaker", "Speaker" }, { "headphones", "Headphones" }, { "disabled", "Off" }, { NULL, NULL } }, "speaker" },
	{ "arq_gba_gb_audio_filter", "Game Boy Audio Filter", NULL,
	  "The capacitor that keeps a Game Boy's sound centered. Accurate: each model's own (the Pocket and "
	  "Color cut more bass; on a GBA, GBA Audio Output's). Remove Offset Only: the original's on every "
	  "model.",
	  NULL, "audio", { { "accurate", "Accurate" }, { "offset", "Remove Offset Only" }, { "disabled", "Off" }, { NULL, NULL } }, "accurate" },
	{ "arq_gba_low_pass_filter", "Low-Pass Filter", NULL,
	  "Softens high notes, as the consoles' small speakers did. Higher is softer.", NULL, "audio",
	  { { "disabled", "Off" }, { "20", "20%" }, { "40", "40%" }, { "60", "60%" }, { "80", "80%" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_left_stick_dpad", "Left Stick as D-Pad", NULL,
	  "The left stick presses the D-pad too, unless it tilts a motion sensor cartridge. Off: the game ignores the left stick, except to tilt.", NULL, "input",
	  { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "enabled" },
	{ "arq_gba_turbo_period", "Turbo Button Period", NULL,
	  "Frames per turbo press: X/Y for A/B, and L2/R2 for L/R in GBA games when L2/R2 Action is Turbo L/R.",
	  NULL, "input",
	  { { NULL, NULL } }, "4" },
	{ "arq_gba_l2_r2", "L2/R2 Action", NULL,
	  "Choose the triggers' action. Off disables trigger fast-forward and turbo. L3 and link screen-layout "
	  "controls remain available. Turbo L/R applies to GBA games. Fast-forward is unavailable in netplay.",
	  NULL, "input", { { "fast forward", "Fast-Forward (Hold)" }, { "toggle", "Fast-Forward (Toggle)" }, { "turbo", "Turbo L/R" }, { "off", "Off" }, { NULL, NULL } }, "fast forward" },
	{ "arq_gba_l3_button", "L3 Button", NULL,
	  "Fast-Forward Toggle: click to start, click again to stop. Soft Reset: hold half a second to press A "
	  "+ B + Select + Start. L3 stays with a Restart or Switch Controller Combo, or the cheat cartridge's "
	  "button, when set to it.",
	  NULL, "input", { { "fast forward", "Fast-Forward Toggle" }, { "soft reset", "Soft Reset (Hold)" }, { "off", "Off" }, { NULL, NULL } }, "fast forward" },
	{ "arq_gba_restart_buttons", "Restart Combo", NULL,
	  "Hold a second to restart that player's console. Select + Start may also quit RetroArch.",
	  NULL, "input",
	  { { "l r start", "L + R + Start" }, { "l r a b", "L + R + A + B" }, { "l3 r3", "L3 + R3" }, { "select start a b", "Select + Start + A + B" }, { "off", "Off" }, { NULL, NULL } },
	  "l r start" },
	{ "arq_gba_gb_tilt", "Tilt Control", NULL,
	  "What tilts motion sensor cartridges; L flicks a Game Boy one. Device Motion uses the device's "
	  "sensors, or the left stick without them and in netplay.",
	  NULL, "input_sensors",
	  { { "left stick", "Left Stick" }, { "right stick", "Right Stick" }, { "d-pad", "D-Pad" }, { "device", "Device Motion" }, { NULL, NULL } }, "left stick" },
	{ "arq_gba_motion_rotation", "Device Motion Sensor Rotation", NULL,
	  "Turns the motion sensor to match the screen if tilting goes the wrong way. Usually 0° in the standalone app, often 90° in RetroArch.",
	  NULL, "input_sensors", { { "0", "0°" }, { "90", "90°" }, { "180", "180°" }, { "270", "270°" }, { NULL, NULL } }, "0" },
	{ "arq_gba_solar_sensor", "Solar Sensor", NULL,
	  "The sunlight a solar sensor cartridge sees. The right stick changes it while playing.", NULL, "input_sensors",
	  { { "0", "0 (Dark)" }, { "1", NULL }, { "2", NULL }, { "3", NULL }, { "4", NULL }, { "5", NULL }, { "6", NULL }, { "7", NULL }, { "8", NULL }, { "9", NULL }, { "10", "10 (Full Sun)" }, { NULL, NULL } }, "5" },
	{ "arq_gba_link_mode", "Link Mode", NULL,
	  "Off: one console. Together: every console on every device. Separate: one console per device. GameCube: link to Dolphin.",
	  NULL, "link",
	  { { "off", "Off" }, { "together", "Together" }, { "separate", "Separate" }, { "gamecube", "GameCube" }, { NULL, NULL } },
	  "off" },
	{ "arq_gba_shared_controls", "Shared Controls", NULL,
	  "With Link Mode Off, how several players share one console: Everyone's buttons all count, or Pass Around gives it to one player at a time.",
	  NULL, "link", { { "off", "Off" }, { "everyone", "Everyone" }, { "pass around", "Pass Around" }, { NULL, NULL } }, "off" },
	{ "arq_gba_link_players", "Number of Players", NULL,
	  "How many consoles run. Four GBAs need a fast device. Applies on Restart.",
	  NULL, "link_players", { { "2", NULL }, { "3", NULL }, { "4", NULL }, { NULL, NULL } }, "2" },
	{ "arq_gba_player2_game", "Player 2's Game", NULL,
	  "Player 2's game, from player 1's folder. Players 3 and 4 play player 1's. Applies on Restart.",
	  NULL, "link_players", { { "same", "Same Game" }, { NULL, NULL } }, "same" },
	{ "arq_gba_link_cartridge", "Player 1's Cartridge", NULL,
	  "With Link Mode Separate or GameCube, Removed starts player 1's console with no cartridge, for a single-pak game sent over the cable. Applies on Restart.",
	  NULL, "link_connection", { { "inserted", "Inserted" }, { "removed", "Removed" }, { NULL, NULL } }, "inserted" },
	{ "arq_gba_link_port", "GBA Link Port", NULL,
	  "The Link Cable, or the Wireless Adapter for games that use it. Applies on Restart.",
	  NULL, "link_connection", { { "cable", "Link Cable" }, { "wireless", "Wireless Adapter" }, { NULL, NULL } }, "cable" },
	{ "arq_gba_gb_link_port", "Game Boy Link Port", NULL,
	  "The Link Cable for two players, or the Four Player Adapter, which 3 or 4 always use. Applies on Restart.",
	  NULL, "link_connection", { { "cable", "Link Cable" }, { "adapter", "Four Player Adapter" }, { NULL, NULL } }, "cable" },
	{ "arq_gba_gb_link_timing", "Game Boy Link Timing", NULL,
	  "Standard: smooth over Wi-Fi, fine for trades. Exact: in step like a real cable, slower over Wi-Fi.",
	  NULL, "link_connection", { { "standard", "Standard" }, { "exact", "Exact" }, { NULL, NULL } }, "standard" },
	{ "arq_gba_gb_printer", "Game Boy Printer", NULL,
	  "With Link Mode Off, a Game Boy Printer on the link port. Printouts are saved as pictures in the save folder.",
	  NULL, "link_connection", { { "off", "Off" }, { "on", "On" }, { NULL, NULL } }, "off" },
	{ "arq_gba_gamecube_address", "Dolphin Address", NULL,
	  "Where Dolphin runs: found on this device or the local network, or this device only.",
	  NULL, "link_connection", { { "auto", "Find on the Network" }, { "127.0.0.1", "This Device" }, { NULL, NULL } }, "auto" },
	{ "arq_gba_link_screens", "Screen Layout", NULL,
	  "How the screens are arranged. R2 changes it while playing.", NULL, "link_screens",
	  { { "side by side", "Side by Side" }, { "top and bottom", "Top and Bottom" }, { "player 1", "Player 1 Only" }, { "player 2", "Player 2 Only" }, { "player 3", "Player 3 Only" }, { "player 4", "Player 4 Only" }, { NULL, NULL } },
	  "side by side" },
	{ "arq_gba_link_l2", "L2 Link Action", NULL,
	  "Choose L2's action in a local link. L2/R2 Action's Off disables fast-forward; Turbo L/R also disables "
	  "layout changes in GBA games. In netplay, L2 selects the previous layout unless Turbo L/R is active.",
	  NULL, "link_screens", { { "fast forward", "Fast-Forward" }, { "previous screens", "Previous Layout" }, { NULL, NULL } }, "fast forward" },
	{ "arq_gba_r2_follows", "Screen Layout Control", NULL,
	  "In netplay, whose L2 and R2 change this device's screens. Auto: this device's player.",
	  NULL, "link_screens",
	  { { "auto", "Auto" }, { "1", "Player 1" }, { "2", "Player 2" }, { "3", "Player 3" }, { "4", "Player 4" }, { NULL, NULL } }, "auto" },
	{ "arq_gba_switch_controller", "Switch Controller Combo", NULL,
	  "Moves controller 1 to the next console (not in netplay). With Pass Around, it takes over.",
	  NULL, "link_screens",
	  { { "start l2 r2", "Start + L2 + R2" }, { "l r a b", "L + R + A + B" }, { "l3 r3", "L3 + R3" }, { "start l3", "Start + L3" }, { "start r3", "Start + R3" }, { "off", "Off" }, { NULL, NULL } },
	  "start l2 r2" },
	{ "arq_gba_player_numbers", "Show Player Numbers", NULL,
	  "Each player's number, faintly, at the top left of their screen.",
	  NULL, "link_screens", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "enabled" },
	{ "arq_gba_send_save", "Send Save", NULL,
	  "Save Manager: sends the chosen save to the linked device. Newest first.",
	  NULL, "media", { { "off", "Off" }, { NULL, NULL } }, "off" },
	{ "arq_gba_receive_into", "Receive Saves Into", NULL,
	  "Save Manager: where a received save goes. Auto: player 2 on the host, yours elsewhere.",
	  NULL, "media",
	  { { "auto", "Auto" }, { "1", "Your Save" }, { "2", "Player 2's Save" }, { "3", "Player 3's Save" }, { "4", "Player 4's Save" }, { NULL, NULL } },
	  "auto" },
	{ "arq_gba_back_up_save", "Back Up Save", NULL,
	  "Copies a player's save to a file named for the time. The game carries on.",
	  NULL, "media", { { "off", "Off" }, { "1", "Player 1" }, { "2", "Player 2" }, { "3", "Player 3" }, { "4", "Player 4" }, { NULL, NULL } }, "off" },
	{ "arq_gba_load_save", "Load Save", NULL,
	  "Loads a backup or another player's save into a console, backing up the old one.",
	  NULL, "media", { { "off", "Off" }, { NULL, NULL } }, "off" },
	{ "arq_gba_load_into", "Load Save Into", NULL,
	  "The player Load Save gives the save to.",
	  NULL, "media", { { "same", "Same Player" }, { "1", "Player 1" }, { "2", "Player 2" }, { "3", "Player 3" }, { "4", "Player 4" }, { NULL, NULL } }, "same" },
	{ "arq_gba_keep_progress", "Keep My Netplay Progress", NULL,
	  "With Link Mode Together, your own save keeps the progress you made in it when the netplay session ends.",
	  NULL, "media", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_gba_new_save", "New Players' Saves", NULL,
	  "A new player's first save: new, or a copy of player 1's. Applies on Restart.",
	  NULL, "media", { { "new", "Create New Save" }, { "copy", "Copy Player 1's Save" }, { NULL, NULL } }, "new" },
	{ "arq_gba_player1_saves", "Player 1's Save Folder", NULL,
	  "Player 1's save: in the save folder, or in arqGBA/Player 1. Applies when a game starts.",
	  NULL, "media", { { "retroarch", "Save Folder" }, { "arq_gba", "arqGBA/Player 1 Folder" }, { NULL, NULL } }, "retroarch" },
	{ "arq_gba_keep_saves", "Backups Kept", NULL,
	  "How many backups to keep per player. Older ones are deleted.",
	  NULL, "media", { { "5", "5" }, { "10", "10" }, { "20", "20" }, { "all", "All" }, { NULL, NULL } }, "10" },
	{ "arq_gba_list_saves", "Backups Listed", NULL,
	  "How many of each player's newest backups Load Save lists.",
	  NULL, "media", { { "10", "10" }, { "20", "20" }, { "40", "40" }, { "80", "80" }, { "126", "126" }, { NULL, NULL } }, "10" },
	{ "arq_gba_safe_saves", "Safe Saves", NULL,
	  "Writes saves to a new file first, so a crash can't leave a broken save.",
	  NULL, "media", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "enabled" },
	{ "arq_gba_action_replay_game", "Game on Top", NULL,
	  "The game plugged into the cheat cartridge (Action Replay, Game Genie, Xploder or CodeBreaker), from "
	  "the games beside it, last played first. Most Recently Played picks the one with the newest save. "
	  "Applies when you go back to the game, which restarts.",
	  NULL, "media_cartridges", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_gba_game_genie_code_1", "Game Genie Code 1", NULL,
	  "A cheat from RetroArch's cheat database, typed into an empty slot on the Game Genie's code screen "
	  "(two-code cheats take two). Applies on Restart. No database? Online Updater > Update Cheats, then "
	  "load the game again.",
	  NULL, "media_cartridges", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_gba_game_genie_code_2", "Game Genie Code 2", NULL,
	  "A cheat from RetroArch's cheat database, typed into an empty slot on the Game Genie's code screen "
	  "(two-code cheats take two). Applies on Restart. No database? Online Updater > Update Cheats, then "
	  "load the game again.",
	  NULL, "media_cartridges", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_gba_game_genie_code_3", "Game Genie Code 3", NULL,
	  "A cheat from RetroArch's cheat database, typed into an empty slot on the Game Genie's code screen "
	  "(two-code cheats take two). Applies on Restart. No database? Online Updater > Update Cheats, then "
	  "load the game again.",
	  NULL, "media_cartridges", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_gba_cheat_import", "Import Cheats from RetroArch", NULL,
	  "Adds RetroArch's database cheats for the game on top to the cartridge's list (skipping ones it has), "
	  "switched off, then restarts. Cheats with a value to pick (XX, YY or ?? in the code) go in as 0; change them in the "
	  "cartridge's code list. Not in netplay.",
	  NULL, "media_cartridges", { { "off", "Off" }, { "import", "Import" }, { NULL, NULL } }, "off" },
	{ "arq_gba_cheat_restore", "Cheat Cartridge Reset", NULL,
	  "Factory Reset empties the lists but keeps each game's master code (Advance codes and imports need "
	  "it). Full Wipe empties everything. Reset to Dump restores its ROM file. Applies when you go back to "
	  "the game, which restarts. Not in netplay.",
	  NULL, "media_cartridges", { { "off", "Off" }, { "factory", "Factory Reset (Keep Master Codes)" }, { "wipe", "Full Wipe (Erase All Contents)" },
	  { "dump", "Reset to Dump (Erase the Different Entries)" }, { NULL, NULL } }, "off" },
	{ "arq_gba_action_replay_switch", "Action Replay Switch", NULL,
	  "The Game Boy Action Replay's switch. On: its menu at power-on, and its codes and button work. Off: "
	  "the game runs alone, with the codes already written (some games need this).",
	  NULL, "media_cartridges", { { "on", "On" }, { "off", "Off" }, { NULL, NULL } }, "on" },
	{ "arq_gba_action_replay_press", "Open Cheat Cartridge Menu", NULL,
	  "Presses the Game Boy cheat cartridge's button once as this menu closes, opening its in-game menu "
	  "(Action Replay or Xploder).",
	  NULL, "media_cartridges", { { "off", "Off" }, { "press", "Open" }, { NULL, NULL } }, "off" },
	{ "arq_gba_action_replay_hold", "Hold Action Replay Button", NULL,
	  "Holds the GBA Action Replay's button while On: for codes that work only while it's held, and "
	  "slow-down, which pauses the game until Off. Turns off when a game starts.",
	  NULL, "media_cartridges", { { "off", "Off" }, { "on", "On" }, { NULL, NULL } }, "off" },
	{ "arq_gba_action_replay_press_mode", "Cheat Cartridge Button Press", NULL,
	  "How the stick click works the GBA Action Replay's button: Toggle holds it until clicked again; Hold, "
	  "only while held.",
	  NULL, "media_cartridges", { { "toggle", "Toggle" }, { "hold", "Hold" }, { NULL, NULL } }, "toggle" },
	{ "arq_gba_action_replay_button", "Cheat Cartridge Button", NULL,
	  "Which stick click is the cheat cartridge's button. Game Boy: opens its menu. GBA: holds the button "
	  "(see Cheat Cartridge Button Press). Off leaves both clicks to their usual uses.",
	  NULL, "media_cartridges", { { "r3", "R3" }, { "l3", "L3" }, { "off", "Off" }, { NULL, NULL } }, "r3" },
	{ "arq_gba_megaduck_slot", "Mega Duck Laptop Cartridge", NULL,
	  "The cartridge in the laptop's slot, from the laptop program's folder; the laptop runs it when asked. Applies on Restart.",
	  NULL, "media_cartridges", { { "none", "None" }, { NULL, NULL } }, "none" },
	{ "arq_gba_layer_selection", "Layer Selection", NULL,
	  "Shows switches to hide the backgrounds, window or sprites, for ripping graphics. Only the picture "
	  "changes; netplay, run-ahead and states aren't affected.",
	  NULL, "advanced", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	LAYER_OPTION("bg0", "Background 0", "Which background is the playfield, the scenery or the status bar differs from game to game."),
	LAYER_OPTION("bg1", "Background 1", NULL),
	LAYER_OPTION("bg2", "Background 2", "In the bitmap modes, the picture is background 2."),
	LAYER_OPTION("bg3", "Background 3", NULL),
	LAYER_OPTION("gb_background", "Background", NULL),
	LAYER_OPTION("gb_window", "Window", "Often a status bar or a menu over the background."),
	LAYER_OPTION("sprites", "Sprites", "Characters, enemies and shots."),
	{ "arq_gba_channel_selection", "Channel Selection", NULL,
	  "Shows a switch per sound channel, for ripping music. Only the sound changes; netplay, run-ahead and "
	  "states aren't affected.",
	  NULL, "advanced", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	CHANNEL_OPTION("pulse1", "Pulse 1", "The tone channels the Game Boy and the GBA share."),
	CHANNEL_OPTION("pulse2", "Pulse 2", NULL),
	CHANNEL_OPTION("wave", "Wave", NULL),
	CHANNEL_OPTION("noise", "Noise", NULL),
	CHANNEL_OPTION("direct_a", "Direct Sound A", "The GBA's sample channels, which most of its games play their music on."),
	CHANNEL_OPTION("direct_b", "Direct Sound B", NULL),
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};

static struct retro_core_option_v2_category optionCategories[] = {
	// A section's groups (section_name) follow it: the standalone frontend shows them on the section's
	// page, under their names, and RetroArch as entries of their own.
	{ "system", "System", "The console the game runs on, its BIOS and its CPU." },
	{ "system_clock", "System: Clock", "The cartridge's clock, for games that keep the time. In netplay, every player needs the same Clock options." },
	{ "system_performance", "System: Performance", "Threads, frame skipping and other ways to run faster on slow devices." },
	{ "video", "Video", "Resolution, colors and the Game Boy's screens." },
	{ "video_lcd", "Video: LCD Effects",
	  "The core draws these on the CPU. arqGBA's LCD shader presets can draw all of them on the GPU instead." },
	{ "audio", "Audio", "How the sound is filtered." },
	{ "input", "Input", "The left stick, the triggers, turbo and the restart combo." },
	{ "input_sensors", "Input: Sensors", "Tilt and solar sensor cartridges." },
	{ "link", "Link", "Playing together: Link Mode, and the link's players, connection, screens and controls." },
	{ "link_players", "Link: Players", "How many consoles, and player 2's game." },
	{ "link_connection", "Link: Connection", "The link cable, the Wireless Adapter, the Four Player Adapter and the GameCube." },
	{ "link_screens", "Link: Screens and Controllers", "How the consoles' screens are shown, and moving a controller between them." },
	{ "media", "Media and Saves", "Backing up, loading and sending saves, and where they are kept." },
	{ "media_cartridges", "Media and Saves: Cartridges", "Cheat cartridges and the game on top, and the Mega Duck laptop's cartridge." },
	{ "advanced", "Advanced", "Switches to hide picture layers and mute sound channels, for ripping graphics and music." },
	{ NULL, NULL, NULL },
};

static struct retro_core_options_v2 optionsV2 = { optionCategories, optionDefinitions };

// A cheat cartridge or a Mega Duck plays alone, whatever Link Mode says.
bool togetherWanted(void) {
	const char* value = optionValue(environment, "arq_gba_link_mode");
	return !actionReplayLoaded && !megaDuckGame && value && !strcmp(value, "together");
}

bool separateWanted(void) {
	const char* value = optionValue(environment, "arq_gba_link_mode");
	return value && !strcmp(value, "separate");
}

bool gamecubeWanted(void) {
	const char* value = optionValue(environment, "arq_gba_link_mode");
	return value && !strcmp(value, "gamecube");
}

int playersWanted(void) {
	const char* value = optionValue(environment, "arq_gba_link_players");
	return clampInt(value ? atoi(value) : 2, 2, MAX_PLAYERS);
}

// Three or four Game Boys always use the Four Player Adapter.
bool adapterWanted(int count) {
	const char* value = optionValue(environment, "arq_gba_gb_link_port");
	return count > 2 || (value && !strcmp(value, "adapter"));
}

// Hides the options that do nothing for the game and Link Mode. RetroArch calls it when an option
// changes, before the core has read it, so it reads the options itself; returns whether that changed
// their labels or which are shown.
bool showOptions(void) {
	bool const advance = gba && !gameBoy;
	// Keep the saved choices intact while explaining when the trigger action overrides them.
	struct retro_core_option_v2_definition* const l2 = optionDefinition("arq_gba_link_l2");
	bool const turbo = advance && optionIs(environment, "arq_gba_l2_r2", "turbo");
	const char* const fastLabel = turbo || optionIs(environment, "arq_gba_l2_r2", "off") ? "Fast-Forward (Disabled)" : "Fast-Forward";
	const char* const layoutLabel = turbo ? "Previous Layout (Disabled)" : "Previous Layout";
	bool changed = strcmp(l2->values[0].label, fastLabel) || strcmp(l2->values[1].label, layoutLabel);
	if (changed) {
		l2->values[0].label = fastLabel;
		l2->values[1].label = layoutLabel;
		if (coreOptions) {
			environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, coreOptions);
			optionsShownSet = false;
		}
	}
	int const devices = advance ? gba->gpio.devices : 0;
	bool const together = togetherWanted();
	bool const linked = together || separateWanted();
	bool const effects = optionIs(environment, "arq_gba_lcd_effects", "enabled");
	bool const scaled = effects && !optionIs(environment, "arq_gba_lcd_grid", "disabled");
	enum LibretroGbClock const gbClock = gameBoy ? libretroGbClock() : LIBRETRO_GB_NO_CLOCK;
	bool const clock = devices & HW_RTC || gbClock;
	bool const gameTime = optionIs(environment, "arq_gba_clock_source", "game") || optionIs(environment, "arq_gba_clock_source", "fixed");
	bool const layers = optionIs(environment, "arq_gba_layer_selection", "enabled");
	bool const channels = optionIs(environment, "arq_gba_channel_selection", "enabled");
	const struct {
		const char* key;
		bool shown;
	} options[] = {
		{ "arq_gba_skip_bios", !gameBoy },
		{ "arq_gba_bios", !gameBoy },
		{ "arq_gba_cpu_clock", true },
		{ "arq_gba_cpu_clock_boot", !optionIs(environment, "arq_gba_cpu_clock", "100") },
		{ "arq_gba_cpu_core", true },
		{ "arq_gba_low_memory", !gameBoy },
		{ "arq_gba_clock_source", clock },
		{ "arq_gba_clock_speed", clock && gameTime },
		{ "arq_gba_clock_days", clock && gbClock != LIBRETRO_GB_HUC3_CLOCK },
		{ "arq_gba_clock_hours", clock && gbClock != LIBRETRO_GB_HUC3_CLOCK },
		{ "arq_gba_clock_reset_allowed", gbClock == LIBRETRO_GB_MBC3_CLOCK || devices & HW_RTC },
		{ "arq_gba_clock_reset", (gbClock == LIBRETRO_GB_MBC3_CLOCK || devices & HW_RTC) && optionIs(environment, "arq_gba_clock_reset_allowed", "enabled") },
		{ "arq_gba_threaded_video", !gameBoy },
		{ "arq_gba_threaded_audio", !gameBoy },
		{ "arq_gba_fast_forward_skip", !gameBoy },
		{ "arq_gba_layer_bg0", !gameBoy && layers },
		{ "arq_gba_layer_bg1", !gameBoy && layers },
		{ "arq_gba_layer_bg2", !gameBoy && layers },
		{ "arq_gba_layer_bg3", !gameBoy && layers },
		{ "arq_gba_layer_gb_background", !advance && layers },
		{ "arq_gba_layer_gb_window", !advance && layers },
		{ "arq_gba_layer_sprites", layers },
		{ "arq_gba_channel_pulse1", channels },
		{ "arq_gba_channel_pulse2", channels },
		{ "arq_gba_channel_wave", channels },
		{ "arq_gba_channel_noise", channels },
		{ "arq_gba_channel_direct_a", !gameBoy && channels },
		{ "arq_gba_channel_direct_b", !gameBoy && channels },
		{ "arq_gba_fast_flash_saves", !gameBoy },
		{ "arq_gba_video_threads", !gameBoy && threadedVideo },
		{ "arq_gba_batched_drawing", !gameBoy && !threadedVideo },
		{ "arq_gba_lcd_ghosting", effects },
		{ "arq_gba_lcd_grid", effects },
		{ "arq_gba_lcd_screen", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") },
		{ "arq_gba_lcd_width_hundreds", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") && optionIs(environment, "arq_gba_lcd_screen", "custom") },
		{ "arq_gba_lcd_width_tens", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") && optionIs(environment, "arq_gba_lcd_screen", "custom") },
		{ "arq_gba_lcd_width_ones", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") && optionIs(environment, "arq_gba_lcd_screen", "custom") },
		{ "arq_gba_lcd_height_hundreds", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") && optionIs(environment, "arq_gba_lcd_screen", "custom") },
		{ "arq_gba_lcd_height_tens", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") && optionIs(environment, "arq_gba_lcd_screen", "custom") },
		{ "arq_gba_lcd_height_ones", effects && optionIs(environment, "arq_gba_lcd_grid", "fit") && optionIs(environment, "arq_gba_lcd_screen", "custom") },
		{ "arq_gba_lcd_gaps", scaled },
		{ "arq_gba_lcd_subpixels", scaled && lcdHasSubpixels() },
		{ "arq_gba_lcd_shadow", scaled && libretroLcdShadow() },
		{ "arq_gba_lcd_shadow_distance", scaled && libretroLcdShadow() && !optionIs(environment, "arq_gba_lcd_shadow", "off") },
		{ "arq_gba_color_correction", !gameBoy },
		// LCD Scale turns HD off, so while it's on HD isn't shown, and comes back as it was.
		{ "arq_gba_hd_affine", !gameBoy && !scaled },
		{ "arq_gba_solar_sensor", !gameBoy && (!advance || devices & HW_LIGHT_SENSOR) },
		{ "arq_gba_gb_tilt", (!gameBoy && !advance) || devices & (HW_TILT | HW_GYRO) || (gameBoy && tiltCartridge) },
		{ "arq_gba_motion_rotation", ((!gameBoy && !advance) || devices & HW_TILT || (gameBoy && tiltCartridge)) && optionIs(environment, "arq_gba_gb_tilt", "device") },
		{ "arq_gba_link_port", !gameBoy && linked },
		{ "arq_gba_gb_model", !advance && !megaDuckGame },
		{ "arq_gba_gb_boot_rom", !advance && !megaDuckGame },
		{ "arq_gba_megaduck_laptop", megaDuckGame },
		{ "arq_gba_megaduck_printer", megaDuckGame },
		{ "arq_gba_megaduck_speech", megaDuckGame },
		{ "arq_gba_megaduck_slot", megaDuckGame },
		{ "arq_gba_action_replay_game", actionReplayLoaded },
		{ "arq_gba_cheat_import", cheatImportable() },
		{ "arq_gba_cheat_restore", cheatRestorable() },
		{ "arq_gba_game_genie_code_1", gameGenieLoaded && genieCheatCount() },
		{ "arq_gba_game_genie_code_2", gameGenieLoaded && genieCheatCount() },
		{ "arq_gba_game_genie_code_3", gameGenieLoaded && genieCheatCount() },
		{ "arq_gba_action_replay_switch", actionReplayLoaded && !gameGenieLoaded && !xploderLoaded && !advance },
		{ "arq_gba_l2_r2", true },
		{ "arq_gba_action_replay_press", actionReplayLoaded && !gameGenieLoaded && !advance },
		{ "arq_gba_action_replay_hold", replayHasButton() && advance },
		{ "arq_gba_action_replay_press_mode", replayHasButton() && advance },
		{ "arq_gba_action_replay_button", replayHasButton() },
		{ "arq_gba_gb_color_correction", !advance },
		{ "arq_gba_gb_audio_filter", !advance },
		{ "arq_gba_gba_audio_output", advance || !gameBoy || (!megaDuckGame && (gbOnAdvance || optionIs(environment, "arq_gba_gb_model", "Game Boy Advance"))) },
		{ "arq_gba_gb_screen", !advance },
		{ "arq_gba_gb_contrast", lcdCastsShadow() },
		{ "arq_gba_gb_advance_border", !advance && !megaDuckGame && (gbOnAdvance || optionIs(environment, "arq_gba_gb_model", "Game Boy Advance")) },
		{ "arq_gba_gb_advance_panel", !advance && !megaDuckGame && (gbOnAdvance || optionIs(environment, "arq_gba_gb_model", "Game Boy Advance")) },
		{ "arq_gba_lcd_interleave", effects && lcdHasSubpixels() },
		{ "arq_gba_lcd_threads", effects && (!optionIs(environment, "arq_gba_lcd_ghosting", "disabled") || !optionIs(environment, "arq_gba_lcd_grid", "disabled") || optionIs(environment, "arq_gba_lcd_interleave", "enabled")) },
		{ "arq_gba_gb_link_port", !advance && together },
		{ "arq_gba_gb_link_timing", !advance && separateWanted() },
		{ "arq_gba_gb_printer", !advance && optionIs(environment, "arq_gba_link_mode", "off") },
		{ "arq_gba_link_players", together },
		{ "arq_gba_link_screens", together },
		{ "arq_gba_link_l2", together },
		{ "arq_gba_r2_follows", together },
		{ "arq_gba_player_numbers", together },
		{ "arq_gba_switch_controller", together || optionIs(environment, "arq_gba_shared_controls", "pass around") },
		{ "arq_gba_shared_controls", optionIs(environment, "arq_gba_link_mode", "off") },
		{ "arq_gba_player2_game", together },
		{ "arq_gba_new_save", together },
		{ "arq_gba_load_into", together && !noGameLoaded() && !netplaySeen && !linkSession() },
		{ "arq_gba_back_up_save", !noGameLoaded() && !netplayJoined },
		{ "arq_gba_load_save", !noGameLoaded() && !netplaySeen && !linkSession() },
		{ "arq_gba_send_save", noGameLoaded() },
		{ "arq_gba_receive_into", noGameLoaded() },
		{ "arq_gba_player1_saves", !noGameLoaded() },
		{ "arq_gba_keep_progress", !noGameLoaded() },
		{ "arq_gba_list_saves", !noGameLoaded() },
		{ "arq_gba_link_cartridge", advance && !actionReplayLoaded && (separateWanted() || gamecubeWanted()) },
		{ "arq_gba_gamecube_address", advance && gamecubeWanted() },
	};
	enum { OPTIONS = COUNT(options) };
	_Static_assert(OPTIONS <= COUNT(optionsShown), "optionsShown has room for every option shown and hidden here");
	for (int i = 0; i < OPTIONS; ++i) {
		if (!optionsShownSet || optionsShown[i] != options[i].shown) {
			optionsShown[i] = options[i].shown;
			struct retro_core_option_display display = { options[i].key, options[i].shown };
			environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
			changed = true;
		}
	}
	optionsShownSet = true;
	return changed;
}

// Sets the options again after a list of choices changed. That shows every option, so they are
// hidden again.
void setOptions(void) {
	environment(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, coreOptions);
	optionsShownSet = false;
	showOptions();
}

// Gives the frontend the options (Arqulators' optionsGive), the choices made here filled in first: as
// definitions it can show and hide, returning true, or to an older frontend as plain variables.
bool giveOptions(retro_environment_t callback) {
	fillTurboPeriods(optionDefinitions);
	fillClockOffsets(optionDefinitions);
	fillScreenSizes(optionDefinitions);
	if (!optionsGive(callback, &optionsV2)) {
		return false;
	}
	coreOptions = &optionsV2;
	struct retro_core_options_update_display_callback display = { showOptions };
	callback(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &display);
	return true;
}

struct retro_core_option_v2_definition* optionDefinition(const char* key) {
	for (struct retro_core_option_v2_definition* definition = optionDefinitions; definition->key; ++definition) {
		if (!strcmp(definition->key, key)) {
			return definition;
		}
	}
	return NULL;
}
