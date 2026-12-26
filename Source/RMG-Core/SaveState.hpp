/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_SAVESTATE_HPP
#define CORE_SAVESTATE_HPP

#include "RomHeader.hpp"
#include "RomSettings.hpp"

#include <filesystem>

enum class CoreSaveStateType
{
	Mupen64Plus = 1,
	Project64   = 2
};

// sets save state slot
bool CoreSetSaveStateSlot(int slot);

// retrieves current save state slot,
// returns -1 on error
int  CoreGetSaveStateSlot(void);

// attempts to increase the save state slot
bool CoreIncreaseSaveStateSlot(void);

// attempts to decrease the save state slot
bool CoreDecreaseSaveStateSlot(void);

// retrieves the file path for
// the save state in the given slot
// for the currently opened ROM
bool CoreGetSaveStatePath(int slot, std::filesystem::path& path);

// retrieves the file path for
// the save state in the given slot
bool CoreGetSaveStatePath(CoreRomHeader header, CoreRomSettings settings, int slot, std::filesystem::path& path);


// saves state
//
// During a rollback match the state is of the first frame whose inputs every
// player has (so no rollback can change it), and it's compressed and written
// in the background: true means the save is on its way, and
// CoreStateCallbackType::SaveStateSaved reports how it went. One save at a
// time, at most one every 10 seconds; see CoreNetplayRefusedLastRequest.
bool CoreSaveState(void);

// saves state to file
// (in a rollback match as above; Project64 states are refused there)
bool CoreSaveState(std::filesystem::path file, CoreSaveStateType type = CoreSaveStateType::Mupen64Plus);

// loads saved state
// (refused during netplay: it would desync this player)
bool CoreLoadSaveState(void);

// loads saved state from file
// (refused during netplay)
bool CoreLoadSaveState(std::filesystem::path file);

// True when the last CoreSaveState, CoreLoadSaveState or CoreTakeScreenshot call
// on this thread was turned down because a rollback match allows only one at a
// time, with a cooldown, or because its game options use RAM a save state can't
// hold (CoreGetNetplayExtraRam). The player has already been told on the on-screen display
// (CoreStateCallbackType::SaveStateRefused / ScreenshotRefused), so the caller
// shows nothing more.
bool CoreNetplayRefusedLastRequest(void);

#ifdef CORE_INTERNAL
#include "Callback.hpp"

// clears the flag CoreNetplayRefusedLastRequest reads, for this thread
void CoreClearNetplayRefusal(void);

// turns a request down in a rollback match: sets the flag and tells the
// player how many seconds are left, or 0 while the last one is still saving
void CoreRefuseNetplayRequest(CoreStateCallbackType type, int secondsLeft);
#endif // CORE_INTERNAL

// saves state to memory buffer for rollback
bool CoreSaveRollbackState(void);

// loads state from memory buffer for rollback
bool CoreLoadRollbackState(void);

// checks if rollback state is available
bool CoreHasRollbackState(void);

#endif // CORE_SAVESTATE_HPP