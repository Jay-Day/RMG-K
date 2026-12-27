/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_ROMSETTINGS_HPP
#define CORE_ROMSETTINGS_HPP

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

struct CoreRomSettings
{
    // rom goodname
    std::string GoodName;
    // rom MD5 string
    std::string MD5;
    // rom save type
    uint16_t SaveType;
    // whether the rom has the 4MB expansion RAM pak disabled
    bool DisableExtraMem;
    // whether the rom supports the transfer pak
    bool TransferPak;
    // Number of CPU cycles per instruction
    int32_t CountPerOp;
    // SI DMA duration
    int32_t SiDMADuration;

    bool operator==(const CoreRomSettings& other) const
    {
        return GoodName == other.GoodName &&
                MD5 == other.MD5 &&
                SaveType == other.SaveType &&
                DisableExtraMem == other.DisableExtraMem &&
                TransferPak == other.TransferPak &&
                CountPerOp == other.CountPerOp &&
                SiDMADuration == other.SiDMADuration;
    }
};

// retrieves the currently opened ROM settings
bool CoreGetCurrentRomSettings(CoreRomSettings& settings);

// stores the currently opened ROM settings as default settings
bool CoreStoreCurrentDefaultRomSettings(void);

// clears the currently opened ROM default settings
bool CoreClearCurrentDefaultRomSettings(void);

// retrieves the currently opened ROM default settings
bool CoreGetCurrentDefaultRomSettings(CoreRomSettings& settings);

// applies the ROM settings to the currently opened ROM
bool CoreApplyRomSettings(CoreRomSettings settings);

// applies the ROM settings settings if they exist
bool CoreApplyRomSettingsOverlay(void);

// The per-game settings every client of a lobby match has to run alike: the
// host's go to everyone, in the pre-match manifest and the replay file, and
// nobody else's own per-game settings count.
struct CoreNetplayRomSettings
{
    uint16_t SaveType = 0;
    bool DisableExtraMem = false;
    bool TransferPak = false;
    int32_t CountPerOp = 0;
    int32_t SiDMADuration = 0;

    // spelled out, not defaulted: the plugins include this header and are
    // built as C++17
    bool operator==(const CoreNetplayRomSettings& other) const
    {
        return SaveType == other.SaveType &&
               DisableExtraMem == other.DisableExtraMem &&
               TransferPak == other.TransferPak &&
               CountPerOp == other.CountPerOp &&
               SiDMADuration == other.SiDMADuration;
    }
    bool operator!=(const CoreNetplayRomSettings& other) const
    {
        return !(*this == other);
    }
};

// What the host of a match on this ROM file sends: its own per-game settings
// when they differ from the ROM database's, or nothing when they don't, except
// that a ROM the database only knows by internal name always sends them. Fails,
// with CoreGetError() saying why, when the ROM can't be read or its settings
// are out of range.
bool CoreGetHostNetplayRomSettings(std::filesystem::path file, std::optional<CoreNetplayRomSettings>& settings);

// Whether the ROM database knows this ROM only by its internal name. Builds
// without that lookup run it with other settings and send none, so a match
// whose host sent none must be refused.
bool CoreRomNeedsHostSettings(std::filesystem::path file);

// Stages what the next lobby match, late join, live replay or replay runs
// its ROM with: the host's settings, or the ROM database's when there are
// none. Offline, Kaillera server and direct games never use them.
void CoreSetNetplayRomSettings(const std::optional<CoreNetplayRomSettings>& settings);

// Drops what's staged, so the next session runs with this PC's own settings.
void CoreClearNetplayRomSettings(void);

// The staged host settings. False when nothing is staged or the match runs
// on the ROM database's.
bool CoreGetNetplayRomSettings(CoreNetplayRomSettings& settings);

// What a lobby match on this ROM file runs on: the staged host settings, or
// the ROM database's without any. Fails when the ROM can't be read.
bool CoreGetMatchRomSettings(std::filesystem::path file, CoreNetplayRomSettings& settings);

// The ROM settings section of the pre-match manifest and of a .krec's ROM
// settings record ("RMGKROM1"). Deserializing refuses values out of range.
std::string CoreSerializeNetplayRomSettings(const CoreNetplayRomSettings& settings);
bool CoreDeserializeNetplayRomSettings(const std::string& in, CoreNetplayRomSettings& settings);

#ifdef CORE_INTERNAL
// CoreStartEmulation, with the ROM open and before it runs: when enabled and
// something is staged, replaces the ROM's settings (this PC's per-game ones
// included) with the staged ones.
bool CoreApplyNetplayRomSettings(bool enabled);
#endif // CORE_INTERNAL

#endif // CORE_ROMSETTINGS_HPP