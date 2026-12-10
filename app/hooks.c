/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

#include "hooks.h"
#include "link.h"

#include <string.h>

// Low Memory needs the game's path, and the app gives the core the game itself.
static bool optionShown(const struct Option* option, bool shown) {
	return strcmp(option->key, "arq_gba_low_memory") && lcdOptionShown(option, shown);
}

static const char* const cardFiles[] = { ".raw", ".bin", NULL };

const struct AppHooks appHooks = {
	.start = cheatDatabaseStart,
	.extrasRows = cheatExtrasRows,
	.cheatRows = cheatGameRows,
	.pictureCame = lcdPictureCame,
	.pictureUpload = lcdPictureUpload,
	.pictureDraw = lcdPictureDraw,
	.rendererGoing = lcdRendererGoing,
	.coreScale = lcdCoreScale,
	.optionRead = lcdOptionRead,
	.optionShown = optionShown,
	.optionRows = lcdOptionRows,
	.groupRows = lcdGroupRows,
	.settingsDefaults = lcdSettingsDefaults,
	.settingRead = lcdSettingRead,
	.settingsWrite = lcdSettingsWrite,
	.netplayPlayer = libretroSetNetplayPlayer,
	.firmwareCrc = libretroFirmwareCrc,
	.sessionValue = netSessionValue,
	.takeSave = libretroTakeSave,
	.sessionEnded = libretroSessionEnded,
	.playOn = libretroPlayOn,
	.saveManagerFolders = libretroSaveManagerFolders,
	.cheevosConsole = netCheevosConsole,
	.discMenu = "e-Reader Cards",
	.disc = "Card",
	.discFiles = cardFiles,
};
