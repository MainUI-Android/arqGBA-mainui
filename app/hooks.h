/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQ_GBA_APP_HOOKS_H
#define ARQ_GBA_APP_HOOKS_H

// What arqGBA adds to the shared app (app-hooks.h has what each hook is for).

#include "app-hooks.h"

bool lcdPictureCame(void);
void lcdPictureUpload(void);
void lcdPictureDraw(SDL_Rect to);
void lcdRendererGoing(void);
float lcdCoreScale(void);
const char* lcdOptionRead(const struct Option* option);
bool lcdOptionShown(const struct Option* option, bool shown);
void lcdOptionRows(const struct Option* option);
void lcdGroupRows(const char* category);
void lcdSettingsDefaults(void);
bool lcdSettingRead(const char* key, const char* value, int n, bool yes);
void lcdSettingsWrite(FILE* f);
const char* netSessionValue(const char* key, const char* value);
uint32_t netCheevosConsole(const uint8_t* data, size_t size);
// cheatdb.c: hands the core the app's copy of RetroArch's cheat database.
void cheatDatabaseStart(void);
// The cheat cartridge's rows in Extras.
void cheatExtrasRows(void);
// The Game tab's Cheats page: RetroArch's cheats for the game.
void cheatGameRows(void);

#endif
